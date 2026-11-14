#include "test_support.h"
#include "header/process/process.h"
#include "header/scheduler/scheduler.h"
#include "header/user/syscall.h"
#define MAX_FILE_BYTES 71681u
static uint8_t file_data[MAX_FILE_BYTES];
static uint8_t file_readback[MAX_FILE_BYTES + 2];
static struct BlockBuffer raw_block;
static struct EXT2BlockGroupDescriptorTable groups;
static const uint32_t file_sizes[] = {511, 512, 513, 6144, 6145, 71680, 71681, 1, 2047, 2048, 2049};
static char *const file_names[] = {"f511", "f512", "f513", "f6144", "f6145", "f71680", "f71681",
                                  "f1", "f2047", "f2048", "f2049"};

static struct EXT2DriverRequest request(char *name, uint32_t parent, void *buf, uint32_t size) {
    uint8_t length = 0;
    if (name != 0) while (name[length]) ++length;
    return (struct EXT2DriverRequest) {
        .buf = buf, .name = name, .name_len = length, .parent_inode = parent,
        .buffer_size = size, .is_directory = size == 0,
    };
}

static uint8_t file_pattern(uint32_t offset, uint8_t seed) {
    return (uint8_t)(offset * 17u + seed * 29u + (offset >> 9));
}

static void generate_file(uint32_t size, uint8_t seed) {
    for (uint32_t i = 0; i < size; ++i) file_data[i] = file_pattern(i, seed);
}

static void create_file(char *name, uint32_t parent, uint32_t size, uint8_t seed) {
    generate_file(size, seed);
    struct EXT2DriverRequest req = request(name, parent, file_data, size);
    require(write(&req) == 0, "FAIL file creation");
    require(filesystem_ext2_is_ready(), "FAIL filesystem status after write");
}

static void check_file(char *name, uint32_t parent, uint32_t size, uint8_t seed) {
    memset(file_readback, 0xC7, sizeof(file_readback));
    struct EXT2DriverRequest req = request(name, parent, file_readback + 1, size);
    require(read(req) == 0, "FAIL file read");
    require(file_readback[0] == 0xC7 && file_readback[size + 1] == 0xC7,
            "FAIL file read buffer canaries");
    for (uint32_t i = 0; i < size; ++i)
        require(file_readback[i + 1] == file_pattern(i, seed), "FAIL file exact contents");
    req.buffer_size = size - 1;
    require(read(req) == 2, "FAIL insufficient-buffer error");
}

static struct EXT2Inode load_inode(uint32_t inode) {
    require(inode != 0 && inode <= GROUPS_COUNT * INODES_PER_GROUP,
            "FAIL invalid on-disk inode number");
    uint32_t group = (inode - 1) / INODES_PER_GROUP;
    uint32_t local = (inode - 1) % INODES_PER_GROUP;
    uint32_t block = groups.table[group].bg_inode_table + local / INODES_PER_TABLE;
    read_blocks(&raw_block, block, 1);
    require(!disk_has_error(), "FAIL raw inode-sector read");
    struct EXT2Inode result;
    memcpy(&result, raw_block.buf + (local % INODES_PER_TABLE) * INODE_SIZE, sizeof(result));
    return result;
}

static uint32_t inode_data_block(const struct EXT2Inode *inode, uint32_t index) {
    if (index < 12) return inode->i_block[index];
    index -= 12;
    uint32_t pointer;
    if (index < 128) {
        read_blocks(&raw_block, inode->i_block[12], 1);
        require(!disk_has_error(), "FAIL raw single pointer read");
        memcpy(&pointer, raw_block.buf + index * 4, 4);
        return pointer;
    }
    index -= 128;
    read_blocks(&raw_block, inode->i_block[13], 1);
    require(!disk_has_error(), "FAIL raw double pointer read");
    memcpy(&pointer, raw_block.buf + (index / 128) * 4, 4);
    read_blocks(&raw_block, pointer, 1);
    require(!disk_has_error(), "FAIL raw double leaf read");
    memcpy(&pointer, raw_block.buf + (index % 128) * 4, 4);
    return pointer;
}

static uint32_t lookup_inode(uint32_t parent, const char *name) {
    uint32_t len = 0;
    while (name[len]) ++len;
    struct EXT2Inode directory = load_inode(parent);
    require(directory.i_mode == EXT2_S_IFDIR, "FAIL lookup parent inode mode");
    for (uint32_t i = 0; i < (directory.i_size + BLOCK_SIZE - 1) / BLOCK_SIZE; ++i) {
        uint32_t block = inode_data_block(&directory, i);
        read_blocks(&raw_block, block, 1);
        require(!disk_has_error(), "FAIL raw directory read");
        for (uint32_t offset = 0; offset < BLOCK_SIZE;) {
            struct EXT2DirectoryEntry entry;
            memcpy(&entry, raw_block.buf + offset, sizeof(entry));
            require(entry.rec_len >= sizeof(entry) && entry.rec_len % 4 == 0 &&
                    entry.rec_len <= BLOCK_SIZE - offset &&
                    entry.name_len <= entry.rec_len - sizeof(entry),
                    "FAIL raw directory record bounds/alignment");
            if (entry.inode != 0 && entry.name_len == len &&
                    memcmp(raw_block.buf + offset + sizeof(entry), name, len) == 0)
                return entry.inode;
            offset += entry.rec_len;
        }
    }
    return 0;
}

static void test_process_creation(void) {
    uint32_t image[5] = {
        USER_IMAGE_MAGIC,
        USER_IMAGE_BASE + sizeof(struct UserImageHeader),
        sizeof(image),
        sizeof(image),
        0xF4
    };
    struct EXT2DriverRequest executable = request("procapp", 1, image, sizeof(image));
    executable.is_directory = false;
    require(write(&executable) == 0, "FAIL process executable creation");
    struct EXT2DriverRequest load = request("procapp", 1, NULL, 0);
    uint32_t free_frames = page_manager_state.free_page_frame_count;
    struct PagingStatistics statistics = paging_statistics();
    require(process_get_current_running_pcb_pointer() == NULL, "FAIL unexpected running process");
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i)
        require(process_create_user_process(load) == PROCESS_CREATE_SUCCESS,
                "FAIL process creation");
    struct ProcessControlBlock *blocked = process_get_process_slot(1);
    require(blocked != NULL, "FAIL scheduler process lookup");
    blocked->metadata.state = PROCESS_STATE_BLOCKED;
    struct ProcessControlBlock *next = scheduler_select_next_process();
    require(next != NULL && next->metadata.pid == 1,
            "FAIL round-robin first process");
    next = scheduler_select_next_process();
    require(next != NULL && next->metadata.pid == 3,
            "FAIL round-robin skips blocked process");
    require(process_set_current_running_pcb_pointer(process_get_process_slot(0)),
            "FAIL scheduler running-process setup");
    next = scheduler_select_next_process();
    require(next != NULL && next->metadata.pid == 3,
            "FAIL round-robin starts after running process");
    require(process_set_current_running_pcb_pointer(NULL),
            "FAIL scheduler running-process cleanup");
    blocked->metadata.state = PROCESS_STATE_READY;
    for (uint32_t pid = 4; pid <= PROCESS_COUNT_MAX; ++pid) {
        next = scheduler_select_next_process();
        require(next != NULL && next->metadata.pid == pid,
                "FAIL round-robin process order");
    }
    next = scheduler_select_next_process();
    require(next != NULL && next->metadata.pid == 1,
            "FAIL round-robin wraps to first process");
    require(process_create_user_process(load) == PROCESS_CREATE_FAIL_MAX_PROCESS_EXCEEDED,
            "FAIL process count limit");
    for (uint32_t pid = 1; pid <= PROCESS_COUNT_MAX; ++pid)
        require(process_destroy(pid), "FAIL process destruction");
    require(!process_destroy(1) && page_manager_state.free_page_frame_count == free_frames &&
            paging_statistics().resident_pages == statistics.resident_pages,
            "FAIL process resources not reclaimed");

    uint32_t large_image[5] = {
        USER_IMAGE_MAGIC,
        USER_IMAGE_BASE + sizeof(struct UserImageHeader),
        0x00C081A0u,
        sizeof(large_image),
        0xF4
    };
    executable.name = "largeapp";
    executable.name_len = 8;
    executable.buf = large_image;
    executable.buffer_size = sizeof(large_image);
    require(write(&executable) == 0, "FAIL large process executable creation");
    load.name = "largeapp";
    load.name_len = 8;
    require(process_create_user_process(load) == PROCESS_CREATE_SUCCESS &&
            process_destroy(PROCESS_COUNT_MAX + 1),
            "FAIL large process address-space allocation");
    require(page_manager_state.free_page_frame_count == free_frames,
            "FAIL large process memory reclamation");
    executable = request("largeapp", 1, NULL, 0);
    executable.is_directory = false;
    require(delete(executable) == 0, "FAIL large process executable cleanup");

    uint32_t invalid_image[5] = {0, USER_IMAGE_BASE + sizeof(struct UserImageHeader),
                                 sizeof(invalid_image), sizeof(invalid_image), 0xF4};
    executable.name = "badapp";
    executable.name_len = 6;
    executable.buf = invalid_image;
    executable.buffer_size = sizeof(invalid_image);
    require(write(&executable) == 0, "FAIL invalid process executable creation");
    load.name = "badapp";
    load.name_len = 6;
    require(process_create_user_process(load) == PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT &&
            page_manager_state.free_page_frame_count == free_frames,
            "FAIL process creation rollback");
    executable = request("procapp", 1, NULL, 0);
    executable.is_directory = false;
    require(delete(executable) == 0, "FAIL process executable cleanup");
    executable = request("badapp", 1, NULL, 0);
    executable.is_directory = false;
    require(delete(executable) == 0, "FAIL invalid executable cleanup");
    log_line("PASS process creation isolation, limits, rollback and resource cleanup");
}

static void check_directory(uint32_t number, uint32_t parent) {
    struct EXT2Inode inode = load_inode(number);
    require(inode.i_mode == EXT2_S_IFDIR && inode.i_size >= BLOCK_SIZE,
            "FAIL directory inode mode/size");
    read_blocks(&raw_block, inode.i_block[0], 1);
    require(!disk_has_error(), "FAIL directory invariants raw read");
    struct EXT2DirectoryEntry dot, dotdot;
    memcpy(&dot, raw_block.buf, sizeof(dot));
    require(dot.inode == number && dot.name_len == 1 && dot.file_type == EXT2_FT_DIR &&
            raw_block.buf[sizeof(dot)] == '.' && dot.rec_len >= 12 && dot.rec_len % 4 == 0,
            "FAIL directory dot invariant");
    require(dot.rec_len + sizeof(dotdot) + 2 <= BLOCK_SIZE, "FAIL dotdot bounds");
    memcpy(&dotdot, raw_block.buf + dot.rec_len, sizeof(dotdot));
    require(dotdot.inode == parent && dotdot.name_len == 2 &&
            dotdot.file_type == EXT2_FT_DIR &&
            memcmp(raw_block.buf + dot.rec_len + sizeof(dotdot), "..", 2) == 0,
            "FAIL directory dotdot invariant");
}

static struct EXT2Superblock load_superblock(void) {
    struct EXT2Superblock super;
    read_blocks(&raw_block, 1, 1);
    require(!disk_has_error(), "FAIL raw superblock read");
    memcpy(&super, raw_block.buf, sizeof(super));
    require(super.s_magic == EXT2_SUPER_MAGIC && super.s_blocks_count == 8192 &&
            super.s_inodes_count == GROUPS_COUNT * INODES_PER_GROUP,
            "FAIL superblock geometry/magic");
    return super;
}

static void verify_saved_files(void) {
    for (uint32_t i = 0; i < sizeof(file_sizes) / sizeof(file_sizes[0]); ++i)
        check_file(file_names[i], 1, file_sizes[i], (uint8_t)i + 1);
    uint32_t dir = lookup_inode(1, "dir");
    uint32_t inner = lookup_inode(dir, "inner");
    require(dir && inner, "FAIL nested directory lookup");
    check_directory(1, 1);
    check_directory(dir, 1);
    check_directory(inner, dir);
    check_file("child", inner, 513, 19);
    check_file("child", dir, 513, 20);
    check_file("reuseB", 1, 513, 23);
    check_file("persist", 1, 37, 29);
    struct EXT2DriverRequest req = request("reuseA", 1, file_readback, sizeof(file_readback));
    require(read(req) == 3, "FAIL deleted file reappeared");
    req = request("tempbig", 1, file_readback, sizeof(file_readback));
    require(read(req) == 3, "FAIL deleted indirect file reappeared");
    struct EXT2Inode unused;
    req = request("empty", 1, &unused, sizeof(unused));
    require(read_directory(&req) == 2, "FAIL deleted directory reappeared");
    struct EXT2Inode direct = load_inode(lookup_inode(1, "f6144"));
    struct EXT2Inode single = load_inode(lookup_inode(1, "f6145"));
    struct EXT2Inode single_end = load_inode(lookup_inode(1, "f71680"));
    struct EXT2Inode doubly = load_inode(lookup_inode(1, "f71681"));
    require(direct.i_block[11] && !direct.i_block[12], "FAIL direct pointer boundary");
    require(single.i_block[12] && !single.i_block[13], "FAIL single pointer start");
    require(single_end.i_block[12] && !single_end.i_block[13], "FAIL single pointer end");
    require(doubly.i_block[13] && !doubly.i_block[14], "FAIL double pointer start");
}

void kernel_test_run(void) {
    initialize_filesystem_ext2();
    require(filesystem_ext2_is_ready(), "FAIL filesystem initialization");
    require(!is_empty_storage(), "FAIL initialized signature");
    (void)load_superblock();
    read_blocks(&raw_block, 2, 1);
    require(!disk_has_error(), "FAIL group descriptor read");
    memcpy(&groups, raw_block.buf, sizeof(groups));
    check_directory(1, 1);
    struct EXT2DriverRequest req = request("persist", 1, file_readback, sizeof(file_readback));
    int8_t marker_result = read(req);
    require(marker_result == 0 || marker_result == 3, "FAIL persistence marker lookup");
    if (marker_result == 0) {
        verify_saved_files();
        initialize_filesystem_ext2();
        require(filesystem_ext2_is_ready(), "FAIL second mount");
        verify_saved_files();
        log_line("PASS FILESYSTEM PERSISTENCE");
        finish(true);
    }
    log_line("PASS filesystem format/signature/superblock/root");
    req = request("missing", 1, file_readback, sizeof(file_readback));
    require(read(req) == 3, "FAIL missing file code");
    require(read_directory(&req) == 2, "FAIL missing directory code");
    require(delete(req) == 1, "FAIL missing delete code");
    req.parent_inode = 0;
    require(read(req) == 4, "FAIL invalid parent read code");
    require(read_directory(&req) == 3, "FAIL invalid parent directory code");
    require(write(&req) == 2, "FAIL invalid parent write code");
    require(delete(req) == 3, "FAIL invalid parent delete code");
    req = request("dir", 1, 0, 0);
    require(write(&req) == 0, "FAIL zero-size directory creation");
    require(read(req) == 1, "FAIL directory passed to file read");
    uint32_t dir = lookup_inode(1, "dir");
    require(dir != 0, "FAIL new directory parent entry");
    struct EXT2Inode directory_result;
    req = request("dir", 1, &directory_result, sizeof(directory_result));
    require(read_directory(&req) == 0 && directory_result.i_mode == EXT2_S_IFDIR,
            "FAIL read_directory inode output");
    req.buffer_size = sizeof(directory_result) - 1;
    require(read_directory(&req) == -1, "FAIL directory buffer shortage");
    req = request("dir", 1, file_data, 1);
    require(write(&req) == 1, "FAIL cross-type duplicate rejection");
    req = request("inner", dir, 0, 0);
    require(write(&req) == 0, "FAIL nested directory creation");
    uint32_t inner = lookup_inode(dir, "inner");
    check_directory(dir, 1);
    check_directory(inner, dir);
    create_file("child", inner, 513, 19);
    create_file("child", dir, 513, 20);
    req = request("dir", 1, 0, 0);
    req.is_directory = false;
    require(delete(req) == 1, "FAIL directory delete selector mismatch");
    req.is_directory = true;
    require(delete(req) == 2, "FAIL nonempty directory deletion");
    req = request(".", 1, 0, 0);
    require(delete(req) == -1, "FAIL root dot deletion protection");
    req = request("..", dir, 0, 0);
    require(delete(req) == -1, "FAIL parent dotdot deletion protection");
    req = request("empty", 1, 0, 0);
    require(write(&req) == 0 && delete(req) == 0, "FAIL empty directory deletion");
    log_line("PASS nested directories/dot entries/nonempty/root protection");
    for (uint32_t i = 0; i < sizeof(file_sizes) / sizeof(file_sizes[0]); ++i) {
        create_file(file_names[i], 1, file_sizes[i], (uint8_t)i + 1);
        check_file(file_names[i], 1, file_sizes[i], (uint8_t)i + 1);
    }
    log_line("PASS filesystem exact bytes/canaries/direct/single/double boundaries");
    req = request("f511", 1, file_data, 511);
    require(write(&req) == 1, "FAIL file duplicate rejection");
    req.buf = &directory_result;
    req.buffer_size = sizeof(directory_result);
    require(read_directory(&req) == 1, "FAIL regular file passed to directory read");
    req = request("f511", 1, 0, 511);
    require(read(req) == -1, "FAIL null output buffer");
    req = request(0, 1, file_data, 1);
    require(read(req) == -1 && read_directory(&req) == -1 &&
            write(&req) == -1 && delete(req) == -1, "FAIL malformed request errors");
    uint32_t regular = lookup_inode(1, "f511");
    req = request("child", regular, file_data, 1);
    require(read(req) == 4 && read_directory(&req) == 3 &&
            write(&req) == 2 && delete(req) == 3, "FAIL regular file as parent");
    log_line("PASS CRUD documented error-code classes");
    struct EXT2Superblock before = load_superblock();
    create_file("reuseA", 1, 513, 21);
    uint32_t old_number = lookup_inode(1, "reuseA");
    struct EXT2Inode old_inode = load_inode(old_number);
    struct EXT2Superblock allocated = load_superblock();
    require(allocated.s_free_inodes_count + 1 == before.s_free_inodes_count &&
            allocated.s_free_blocks_count + 2 == before.s_free_blocks_count,
            "FAIL direct allocation counters");
    req = request("reuseA", 1, 0, 0);
    require(delete(req) == 1, "FAIL regular delete selector mismatch");
    req.is_directory = false;
    require(delete(req) == 0, "FAIL direct file delete");
    struct EXT2Superblock after = load_superblock();
    require(after.s_free_inodes_count == before.s_free_inodes_count &&
            after.s_free_blocks_count == before.s_free_blocks_count,
            "FAIL direct delete resource reclamation");
    create_file("reuseB", 1, 513, 23);
    uint32_t new_number = lookup_inode(1, "reuseB");
    struct EXT2Inode new_inode = load_inode(new_number);
    require(new_number == old_number && new_inode.i_block[0] == old_inode.i_block[0] &&
            new_inode.i_block[1] == old_inode.i_block[1], "FAIL first-fit inode/block reuse");
    before = load_superblock();
    create_file("tempbig", 1, MAX_FILE_BYTES, 25);
    check_file("tempbig", 1, MAX_FILE_BYTES, 25);
    req = request("tempbig", 1, 0, 0);
    req.is_directory = false;
    require(delete(req) == 0, "FAIL double indirect file deletion");
    after = load_superblock();
    require(after.s_free_inodes_count == before.s_free_inodes_count &&
            after.s_free_blocks_count == before.s_free_blocks_count,
            "FAIL indirect metadata resource reclamation");
    log_line("PASS first-fit reuse/counters/direct+indirect deallocation");
    before = load_superblock();
    for (uint32_t cycle = 0; cycle < 24; ++cycle) {
        create_file("cycle", inner, cycle % 2 ? 2049 : 512, (uint8_t)cycle);
        check_file("cycle", inner, cycle % 2 ? 2049 : 512, (uint8_t)cycle);
        req = request("cycle", inner, 0, 0);
        req.is_directory = false;
        require(delete(req) == 0, "FAIL repeated cycle deletion");
        after = load_superblock();
        require(after.s_free_inodes_count == before.s_free_inodes_count &&
                after.s_free_blocks_count == before.s_free_blocks_count,
                "FAIL repeated cycle allocation leak");
    }
    log_line("PASS 24 create/read/delete cycles with unchanged allocation counts");
    test_process_creation();
    create_file("persist", 1, 37, 29);
    verify_saved_files();
    initialize_filesystem_ext2();
    require(filesystem_ext2_is_ready(), "FAIL filesystem same-boot reopen");
    verify_saved_files();
    log_line("PASS FILESYSTEM FIRST BOOT");
    finish(true);
}
