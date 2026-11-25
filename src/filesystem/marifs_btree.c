#include "header/filesystem/marifs_btree.h"
#include "header/stdlib/string.h"

#ifdef MARIFS_HOST_BUILD
#include <stdlib.h>
static void *bp_alloc(size_t sz) { return calloc(1, sz); }
static void  bp_free(void *p) { free(p); }
#else
#include "header/memory/kheap.h"
static void *bp_alloc(size_t sz) { return kzalloc(sz); }
static void  bp_free(void *p) { kfree(p); }
#endif

uint64_t marifs_hash_name(const char *name, uint8_t len) {
    /* 64-bit FNV-1a hash */
    uint64_t h = 14695981039346656037ULL;
    for (uint8_t i = 0; i < len; ++i) {
        h ^= (uint8_t)name[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static struct BPTreeNode *alloc_node(struct BPTree *tree, bool is_leaf) {
    struct BPTreeNode *n = (struct BPTreeNode *)bp_alloc(sizeof(struct BPTreeNode));
    if (!n) return NULL;
    n->is_leaf = is_leaf;
    tree->stats.node_count++;
    if (is_leaf) tree->stats.leaf_count++;
    return n;
}

static void free_subtree(struct BPTreeNode *node) {
    if (!node) return;
    if (!node->is_leaf) {
        for (uint16_t i = 0; i <= node->num_keys; ++i)
            free_subtree(node->children[i]);
    }
    bp_free(node);
}

void bptree_init(struct BPTree *tree) {
    if (!tree) return;
    memset(tree, 0, sizeof(*tree));
}

void bptree_clear(struct BPTree *tree) {
    if (!tree) return;
    free_subtree(tree->root);
    memset(tree, 0, sizeof(*tree));
}

/*
 * find_leaf: Descends the Order-8 B+ Tree from root to the leftmost leaf node
 * that can contain `key` (handling duplicate keys across leaf splits), counting
 * tree hops for `find -v` / `fsinfo` diagnostics.
 */
static struct BPTreeNode *find_leaf(struct BPTree *tree, uint64_t key, uint32_t *hops) {
    struct BPTreeNode *cur = tree->root;
    uint32_t h = 0;
    while (cur && !cur->is_leaf) {
        ++h;
        uint16_t i = 0;
        while (i < cur->num_keys && key > cur->keys[i]) ++i;
        cur = cur->children[i];
    }
    if (cur) ++h;
    if (hops) *hops = h;
    return cur;
}

struct InsertResult {
    bool               split;
    uint64_t           promoted_key;
    struct BPTreeNode *right_child;
    bool               ok;
};

/*
 * insert_recursive: Recursive B+ Tree insertion with OOM-safe bottom-up node
 * splitting. Pre-allocates sibling nodes before mutating full nodes so OOM
 * leaves the tree intact; splits full leaves (linking `next_leaf`) or internal
 * nodes (pushing the middle key upward).
 */
static struct InsertResult insert_recursive(struct BPTree *tree, struct BPTreeNode *node,
                                            uint64_t key, uint32_t value) {
    struct InsertResult res = { .split = false, .promoted_key = 0, .right_child = NULL, .ok = true };

    if (node->is_leaf) {
        uint16_t pos = 0;
        while (pos < node->num_keys && node->keys[pos] < key) ++pos;
        /* Update if exact (key, value) already present */
        for (uint16_t j = pos; j < node->num_keys && node->keys[j] == key; ++j) {
            if (node->values[j] == value) return res;
        }
        struct BPTreeNode *right = NULL;
        if (node->num_keys >= BPTREE_MAX_KEYS) {
            right = alloc_node(tree, true);
            if (!right) { res.ok = false; return res; }
        }
        for (uint16_t j = node->num_keys; j > pos; --j) {
            node->keys[j] = node->keys[j - 1u];
            node->values[j] = node->values[j - 1u];
        }
        node->keys[pos] = key;
        node->values[pos] = value;
        node->num_keys++;
        tree->stats.key_count++;

        if (!right)
            return res;

        /* Split leaf */
        uint16_t mid = node->num_keys / 2u;
        uint16_t right_cnt = (uint16_t)(node->num_keys - mid);
        for (uint16_t i = 0; i < right_cnt; ++i) {
            right->keys[i] = node->keys[mid + i];
            right->values[i] = node->values[mid + i];
        }
        right->num_keys = right_cnt;
        node->num_keys = mid;
        right->next_leaf = node->next_leaf;
        node->next_leaf = right;

        res.split = true;
        res.promoted_key = right->keys[0];
        res.right_child = right;
        return res;
    }

    /* Internal node descent */
    uint16_t idx = 0;
    while (idx < node->num_keys && key >= node->keys[idx]) ++idx;
    struct InsertResult child_res = insert_recursive(tree, node->children[idx], key, value);
    if (!child_res.ok || !child_res.split)
        return child_res;

    struct BPTreeNode *right = NULL;
    if (node->num_keys >= BPTREE_MAX_KEYS) {
        right = alloc_node(tree, false);
        if (!right) { res.ok = false; return res; }
    }

    /* Insert promoted key + right_child into this internal node */
    for (uint16_t j = node->num_keys; j > idx; --j) {
        node->keys[j] = node->keys[j - 1u];
        node->children[j + 1u] = node->children[j];
    }
    node->keys[idx] = child_res.promoted_key;
    node->children[idx + 1u] = child_res.right_child;
    node->num_keys++;

    if (!right)
        return res;

    /* Split internal node */
    uint16_t mid = node->num_keys / 2u;
    uint64_t up_key = node->keys[mid];
    uint16_t right_cnt = (uint16_t)(node->num_keys - mid - 1u);
    for (uint16_t i = 0; i < right_cnt; ++i) {
        right->keys[i] = node->keys[mid + 1u + i];
        right->children[i] = node->children[mid + 1u + i];
    }
    right->children[right_cnt] = node->children[node->num_keys];
    right->num_keys = right_cnt;
    node->num_keys = mid;

    res.split = true;
    res.promoted_key = up_key;
    res.right_child = right;
    return res;
}

/*
 * Inserts a `(key, value)` pair into the Order-8 B+ Tree, supporting duplicate
 * keys (needed when multiple files share a name across directories). Creates the
 * initial root leaf on an empty tree, delegates insertion to `insert_recursive`,
 * and allocates a new root one level higher whenever the root splits.
 */
bool bptree_insert(struct BPTree *tree, uint64_t key, uint32_t value) {
    if (!tree) return false;
    if (!tree->root) {
        tree->root = alloc_node(tree, true);
        if (!tree->root) return false;
        tree->root->keys[0] = key;
        tree->root->values[0] = value;
        tree->root->num_keys = 1;
        tree->stats.height = 1;
        tree->stats.key_count = 1;
        return true;
    }
    struct InsertResult res = insert_recursive(tree, tree->root, key, value);
    if (!res.ok) return false;
    if (res.split) {
        struct BPTreeNode *new_root = alloc_node(tree, false);
        if (!new_root) return false;
        new_root->keys[0] = res.promoted_key;
        new_root->children[0] = tree->root;
        new_root->children[1] = res.right_child;
        new_root->num_keys = 1;
        tree->root = new_root;
        tree->stats.height++;
    }
    return true;
}

/*
 * Deletes an exact `(key, value)` entry from the B+ Tree. Descends to the
 * leftmost matching leaf via `find_leaf`, scans forward across linked `next_leaf`
 * nodes for the matching value, compacts the leaf array, and frees the root if
 * the tree becomes completely empty.
 */
bool bptree_remove(struct BPTree *tree, uint64_t key, uint32_t value) {
    if (!tree || !tree->root) return false;
    uint32_t hops = 0;
    struct BPTreeNode *leaf = find_leaf(tree, key, &hops);
    tree->stats.last_search_hops = hops;
    while (leaf) {
        for (uint16_t i = 0; i < leaf->num_keys; ++i) {
            if (leaf->keys[i] > key) return false;
            if (leaf->keys[i] == key && leaf->values[i] == value) {
                for (uint16_t j = i; j + 1u < leaf->num_keys; ++j) {
                    leaf->keys[j] = leaf->keys[j + 1u];
                    leaf->values[j] = leaf->values[j + 1u];
                }
                leaf->num_keys--;
                if (tree->stats.key_count > 0) tree->stats.key_count--;
                if (leaf == tree->root && leaf->num_keys == 0) {
                    bp_free(tree->root);
                    tree->root = NULL;
                    tree->stats.height = 0;
                    if (tree->stats.node_count > 0) tree->stats.node_count--;
                    if (tree->stats.leaf_count > 0) tree->stats.leaf_count--;
                }
                return true;
            }
        }
        leaf = leaf->next_leaf;
    }
    return false;
}

bool bptree_find_one(struct BPTree *tree, uint64_t key, uint32_t *out_value) {
    if (!tree || !tree->root) return false;
    uint32_t hops = 0;
    struct BPTreeNode *leaf = find_leaf(tree, key, &hops);
    tree->stats.last_search_hops = hops;
    while (leaf) {
        for (uint16_t i = 0; i < leaf->num_keys; ++i) {
            if (leaf->keys[i] > key) return false;
            if (leaf->keys[i] == key) {
                if (out_value) *out_value = leaf->values[i];
                return true;
            }
        }
        leaf = leaf->next_leaf;
    }
    return false;
}

/*
 * Collects up to `max_values` values whose keys fall in `[key_lo, key_hi]`.
 * Jumps straight to the first candidate leaf via `find_leaf` in O(log N) hops,
 * then streams sequentially along the linked leaf chain (`next_leaf`) until keys
 * exceed `key_hi`—the core speedup behind MariFS lookups and `find`.
 */
uint32_t bptree_find_range(struct BPTree *tree, uint64_t key_lo, uint64_t key_hi,
                           uint32_t *out_values, uint32_t max_values) {
    if (!tree || !tree->root || !out_values || !max_values) return 0;
    uint32_t hops = 0;
    struct BPTreeNode *leaf = find_leaf(tree, key_lo, &hops);
    tree->stats.last_search_hops = hops;
    uint32_t found = 0;
    while (leaf && found < max_values) {
        for (uint16_t i = 0; i < leaf->num_keys && found < max_values; ++i) {
            if (leaf->keys[i] > key_hi) return found;
            if (leaf->keys[i] >= key_lo)
                out_values[found++] = leaf->values[i];
        }
        leaf = leaf->next_leaf;
    }
    return found;
}
