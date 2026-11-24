#ifndef _MARIFS_BTREE_H
#define _MARIFS_BTREE_H

#include <stdint.h>
#include <stdbool.h>

/* Order-8 B+ Tree (max 7 keys per node, min 3 keys; leaf nodes linked for range scans) */
#define BPTREE_MAX_KEYS  7u
#define BPTREE_MIN_KEYS  3u

struct BPTreeNode {
    bool               is_leaf;
    uint16_t           num_keys;
    uint64_t           keys[BPTREE_MAX_KEYS + 1u];
    union {
        struct BPTreeNode *children[BPTREE_MAX_KEYS + 2u];
        uint32_t           values[BPTREE_MAX_KEYS + 1u];
    };
    struct BPTreeNode *next_leaf;
};

struct BPTreeStats {
    uint32_t height;
    uint32_t node_count;
    uint32_t leaf_count;
    uint32_t key_count;
    uint32_t last_search_hops;
};

struct BPTree {
    struct BPTreeNode *root;
    struct BPTreeStats stats;
};

void     bptree_init(struct BPTree *tree);
void     bptree_clear(struct BPTree *tree);
bool     bptree_insert(struct BPTree *tree, uint64_t key, uint32_t value);
bool     bptree_remove(struct BPTree *tree, uint64_t key, uint32_t value);
bool     bptree_find_one(struct BPTree *tree, uint64_t key, uint32_t *out_value);
uint32_t bptree_find_range(struct BPTree *tree, uint64_t key_lo, uint64_t key_hi,
                           uint32_t *out_values, uint32_t max_values);
uint64_t marifs_hash_name(const char *name, uint8_t len);

#endif
