#ifndef VM_SPT_H
#define VM_SPT_H

#include <hash.h>
#include <stdbool.h>
#include <stddef.h> // for size_t
#include <stdint.h> // for uint32_t
#include "filesys/file.h"
#include "filesys/off_t.h"
#include "threads/thread.h"

enum page_type
    {
        // PAGE_FILE(실행 파일에서 읽어올 떄)
        // PAGE_ZERO(0으로 채운 채로 시작할 때)
        // PAGE_SWAP(swap 디스크에 있을 때)
        PAGE_FILE, PAGE_ZERO, PAGE_SWAP
    };

struct page
    {
        // 정보
        void *upage; // 유저 페이지 시작 주소 (key)
        bool writable; // 쓰기 가능 여부

        // 상태
        bool loaded; // frame에 load + pg table 매핑 상태
        void *kpage; // frame의 커널 주소(loaded=true일 때), or NULL
        enum page_type type; // 메모리에 없을 때 어디서 데이터를 가져올지. 
    
        // PAGE_FILE이라면
        struct file *file; 
        off_t ofs;
        uint32_t read_bytes; // 파일에서 읽을 바이트 수
        uint32_t zero_bytes; // 0으로 채울 바이트 수(4096(4KB) - read_bytes)
    
        // PAGE_SWAP 이라면
        size_t swap_slot; // swap disk에서 이 페이지가 저장된 slot 번호

        struct hash_elem elem;
    };

void spt_init(struct hash *spt);
void spt_destroy(struct hash *spt);

struct page *spt_find(struct thread *t, void *addr);

// entry 추가 함수
bool spt_add_file(void *upage, struct file *file, off_t ofs, 
    uint32_t read_bytes, uint32_t zero_bytes, bool writable);
struct page *spt_add_zero(void *upage, bool writable);

bool spt_pin_buffer(const void *buffer, size_t size);
void spt_unpin_buffer(const void *buffer, size_t size);

bool spt_is_stack_access(const void *addr, const void *esp);
bool spt_grow_stack(const void *addr);

// 메모리에 load하는 함수
bool spt_load(struct page *p);

#endif