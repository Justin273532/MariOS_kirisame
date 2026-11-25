#ifndef _USER_SYSCALL_H
#define _USER_SYSCALL_H

#include <stdint.h>
#include <stdbool.h>
#include "header/filesystem/marifs.h"
#include "header/driver/cmos.h"

/* Compatibility aliases so legacy headers/code work directly with MariFS */
#define DISK_SPACE        MARIFS_DISK_BYTES
#define EXT2DriverRequest MariFSRequest
#define EXT2DirectoryItem MariFSDirItem
#define EXT2_FT_UNKNOWN   FS_FT_UNKNOWN
#define EXT2_FT_REG_FILE  FS_FT_REG_FILE
#define EXT2_FT_DIR       FS_FT_DIR

enum SyscallService {
    SYS_READ              = 0,
    SYS_READ_DIRECTORY    = 1,
    SYS_WRITE             = 2,
    SYS_DELETE            = 3,
    SYS_GETCHAR           = 4,
    SYS_PUTCHAR           = 5,
    SYS_PUTS              = 6,
    SYS_KEYBOARD_ACTIVATE = 7,
    SYS_LIST              = 8,
    SYS_LOOKUP            = 9,
    SYS_MOVE              = 10,
    SYS_MEMORY_STATS      = 11,
    SYS_EXIT              = 12,
    SYS_EXEC              = 13,
    SYS_KILL              = 14,
    SYS_PS                = 15,
    SYS_GET_TIME          = 16,
    SYS_PUTS_AT           = 17,
    SYS_YIELD             = 18,
    SYS_GET_TICKS         = 19,
    SYS_READ_KEY          = 20,
    SYS_GFX_ENTER         = 21,
    SYS_GFX_EXIT          = 22,
    SYS_GFX_BLIT          = 23,
    SYS_KEY_STATE         = 24,
    SYS_GFX_PALETTE       = 25,
    SYS_WAD_INFO          = 26,
    SYS_WAD_READ          = 27,

    /* MariFS + B+ Tree + Heap + MXEF Process + Drivers + Compositor */
    SYS_FS_READ_OFFSET    = 28,
    SYS_FS_BTREE_FIND     = 29,
    SYS_FS_INFO           = 30,
    SYS_SBRK              = 31,
    SYS_KHEAP_STATS       = 32,
    SYS_EXEC_EX           = 33,
    SYS_WAITPID           = 34,
    SYS_GET_CWD           = 35,
    SYS_SET_CWD           = 36,
    SYS_READ_STDIN        = 37,
    SYS_CLEAR_SCREEN      = 38,
    SYS_SET_WALLPAPER     = 39,
    SYS_POWER             = 40,
    SYS_SPEAKER           = 41,
    SYS_MOUSE_STATE       = 42,
    SYS_NET_INFO          = 43,
    SYS_UDP_BIND          = 44,
    SYS_UDP_SEND          = 45,
    SYS_UDP_RECV          = 46,
    SYS_UDP_CLOSE         = 47,
    SYS_WIN_CREATE        = 48,
    SYS_WIN_PRESENT       = 49,
    SYS_WIN_DESTROY       = 50,
    SYS_WIN_POLL_EVENT    = 51,
    SYS_GFX_BLIT32        = 52,
    SYS_GET_MODIFIERS     = 53,
    SYS_GFX_BLIT_GRAY640  = 54,
    SYS_TERM_SCROLL       = 55,
    SYS_AUDIO_START       = 56,
    SYS_AUDIO_WRITE       = 57,
    SYS_AUDIO_STOP        = 58,
    SYS_AUDIO_QUEUED      = 59,
};

#define HELD_W      (1u << 0)
#define HELD_A      (1u << 1)
#define HELD_S      (1u << 2)
#define HELD_D      (1u << 3)
#define HELD_UP     (1u << 4)
#define HELD_DOWN   (1u << 5)
#define HELD_LEFT   (1u << 6)
#define HELD_RIGHT  (1u << 7)
#define HELD_SPACE  (1u << 8)
#define HELD_CTRL   (1u << 9)
#define HELD_SHIFT  (1u << 10)
#define HELD_E      (1u << 11)
#define HELD_F      (1u << 12)
#define HELD_Q      (1u << 13)
#define HELD_ESC    (1u << 14)
#define HELD_1      (1u << 15)
#define HELD_2      (1u << 16)
#define HELD_3      (1u << 17)
#define HELD_4      (1u << 18)
#define HELD_MAP    (1u << 19)
#define HELD_R      (1u << 20)

#define USER_KEY_ESCAPE    0x0001u
#define USER_KEY_BACKSPACE 0x000Eu
#define USER_KEY_TAB       0x000Fu
#define USER_KEY_ENTER     0x001Cu
#define USER_KEY_SPACE     0x0039u
#define USER_KEY_HOME      0x0147u
#define USER_KEY_UP        0x0148u
#define USER_KEY_PAGE_UP   0x0149u
#define USER_KEY_LEFT      0x014Bu
#define USER_KEY_RIGHT     0x014Du
#define USER_KEY_END       0x014Fu
#define USER_KEY_DOWN      0x0150u
#define USER_KEY_PAGE_DOWN 0x0151u
#define USER_KEY_DELETE    0x0153u

#define USER_MOD_SHIFT     0x0003u
#define USER_MOD_CTRL      0x000Cu
#define USER_MOD_ALT       0x0030u

struct UserKeyEvent {
    uint16_t key;
    uint8_t  character;
    uint8_t  pressed;
} __attribute__((packed));

#define USER_IMAGE_MAGIC 0x55534F4Du
#define USER_IMAGE_BASE  0x00400000u
#define USER_IMAGE_LIMIT 0x04000000u
#define USER_STACK_TOP   0xBFFFF000u
#define USER_STACK_PAGES 32u

#define USER_PROCESS_NAME_MAX 32u
#define USER_EXEC_MAX_ARGS    32u

struct UserImageHeader {
    uint32_t magic, entry, memory_size, file_size;
};

struct UserProcessInfo {
    uint32_t pid;
    uint8_t  state;
    char     name[USER_PROCESS_NAME_MAX];
    uint32_t page_count;
    uint32_t heap_bytes;
} __attribute__((packed));

struct UserFSReadOffsetReq {
    uint32_t offset;
    void    *buf;
    uint32_t length;
} __attribute__((packed));

struct UserBTreeFindResult {
    uint32_t count;
    uint32_t btree_hops;
    uint32_t btree_height;
    uint32_t entry_ids[32];
    char     paths[32][128];
} __attribute__((packed));

struct UserExecExReq {
    uint32_t    parent_inode;
    const char *name;
    uint8_t     name_len;
    uint8_t     capture_stdout;
    uint16_t    argc;
    const char *const *argv;
    uint32_t    cwd_inode;
    const void *stdin_buf;
    uint32_t    stdin_len;
} __attribute__((packed));

struct UserPipeCapture {
    void    *buf;
    uint32_t capacity;
    uint32_t out_len;
} __attribute__((packed));

struct UserMouseState {
    int32_t  x;
    int32_t  y;
    int32_t  wheel;   /* monotonic scroll counter: negative=up, positive=down */
    uint8_t  buttons; /* bit 0=left, bit 1=right, bit 2=middle */
    uint8_t  present;
    uint8_t  has_wheel;
    uint8_t  _pad;
} __attribute__((packed));

struct UserNetInfo {
    uint8_t  present;
    uint8_t  mac[6];
    uint8_t  _pad;
    uint32_t ip;       /* network/big-endian IPv4 */
    uint32_t gateway;
    uint32_t netmask;
    uint32_t tx_packets;
    uint32_t rx_packets;
    uint32_t udp_tx;
    uint32_t udp_rx;
} __attribute__((packed));

#define USER_UDP_MAX_PAYLOAD 512u
struct UserUDPPacket {
    uint32_t ip;       /* destination IP on send; source IP on recv */
    uint16_t src_port;
    uint16_t dst_port;
    uint16_t length;
    uint16_t _pad;
    uint8_t  data[USER_UDP_MAX_PAYLOAD];
} __attribute__((packed));

struct UserWinCreateReq {
    int32_t  x;
    int32_t  y;
    uint32_t width;
    uint32_t height;
    char     title[32];
} __attribute__((packed));

#define WIN_EVENT_NONE        0u
#define WIN_EVENT_KEY         1u
#define WIN_EVENT_MOUSE_DOWN  2u
#define WIN_EVENT_MOUSE_MOVE  3u
#define WIN_EVENT_MOUSE_UP    4u
#define WIN_EVENT_CLOSE       5u

struct UserWinEvent {
    uint8_t  type;
    uint8_t  buttons;
    uint16_t key;
    uint8_t  character;
    uint8_t  pressed;
    int16_t  mx;
    int16_t  my;
} __attribute__((packed));

struct UserKHeapStats {
    uint32_t total_bytes;
    uint32_t used_bytes;
    uint32_t free_bytes;
    uint32_t alloc_count;
    uint32_t free_count;
    uint32_t slab_count;
} __attribute__((packed));

#ifndef USER_PROGRAM
uint32_t syscall_dispatch(uint32_t service, uint32_t ebx, uint32_t ecx, uint32_t edx);
bool     user_launch_shell(void);
#else
static inline int32_t user_syscall(uint32_t service, uintptr_t b, uintptr_t c, uintptr_t d) {
    __asm__ volatile("int $0x30" : "+a"(service) : "b"(b), "c"(c), "d"(d) : "memory", "cc");
    return (int32_t)service;
}
#endif

#endif
