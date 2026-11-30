// SPT(Supplemental Page Table) 구현
// hash table로 구현. 키: upage, 값: struct page

#define STACK_LIMIT (8*1024*1024) // 메뉴얼

#include "vm/spt.h"
#include <debug.h>
#include <string.h>
#include "threads/malloc.h"
#include "threads/palloc.h" // for PAL_ZERO
#include "threads/synch.h"
#include "threads/vaddr.h"
#include "userprog/pagedir.h"
#include "vm/frame.h"
#include "vm/swap.h" // for swap_in


// 전역 락. (process.c에도 있기 떄문에 extern)
extern struct lock filesys_lock;
static unsigned
page_hash(const struct hash_elem *e, void *aux UNUSED)
{
    const struct page *p = hash_entry(e, struct page, elem);
    return hash_bytes(&p->upage, sizeof p->upage);
}

// a가 b보다 작으면 true
static bool
page_less(const struct hash_elem *a, const struct hash_elem *b,
          void *aux UNUSED)
{
    const struct page *pa = hash_entry(a, struct page, elem);
    const struct page *pb = hash_entry(b, struct page, elem);
    return pa->upage < pb->upage;
}

static void
page_destroy (struct hash_elem *e, void *aux UNUSED)
{
    struct page *p = hash_entry(e, struct page, elem);

    if(p->swap_slot != SWAP_ERROR)
        swap_free(p->swap_slot);
    free(p);
}

void spt_init(struct hash *spt)
{
    hash_init(spt, page_hash, page_less, NULL);
    // page_hash, page_less 등록, 버킷 배열 malloc
}

void 
spt_destroy(struct hash *spt)
{
    hash_destroy(spt, page_destroy);
}

struct page *
spt_find (struct thread* t, void *addr)
{
    struct page key;

    key.upage = pg_round_down(addr); // 하위 12비트 0으로
    struct hash_elem *e = hash_find(&t->spt, &key.elem);
    return e!= NULL ? hash_entry(e, struct page, elem) : NULL;
}

static struct page *
spt_new(void *upage, bool writable, enum page_type type)
{
    // spt entry는 malloc: 함수가 끝나고도 SPT 안에 있고, evict되면 안 되므로 
    struct page *p = malloc(sizeof *p);
    if(p==NULL)
        return NULL;

    p->upage = upage; // key
    p->writable = writable;
    p->loaded = false;
    p->kpage = NULL;
    p->type = type;

    p->file = NULL;
    p->ofs = 0;
    p->read_bytes = 0;
    p->zero_bytes = 0;
    p->swap_slot = SWAP_ERROR;

    // 현재 스레드의 SPT에 삽입
    if(hash_insert(&thread_current() -> spt, &p->elem)!= NULL)
    {
        free(p);
        return NULL;
    }
    return p;
}

// 실행 파일에서 읽을 page를 SPT에 추가. 
bool 
spt_add_file(void *upage, struct file *file, off_t ofs,
             uint32_t read_bytes, uint32_t zero_bytes, bool writable)
{
    struct page *p = spt_new(upage, writable, PAGE_FILE);
    if(p==NULL)
        return false;
    
    p->file = file;
    p->ofs = ofs;
    p->read_bytes = read_bytes;
    p->zero_bytes = zero_bytes;
    return true;
}

struct page*
spt_add_zero(void *upage, bool writable)
{
    return spt_new(upage, writable, PAGE_ZERO);
}

bool 
spt_load(struct page *p)
{
    struct thread *t = thread_current();

    ASSERT(!p->loaded); // 메모리에 없는 것만 올린다. 

    void *kpage = frame_alloc(p->type == PAGE_ZERO? PAL_ZERO : 0, p);
    if(kpage == NULL)
        return false; // frame이 부족한 것이므로 false
    switch (p->type)
    {
        case PAGE_FILE:
        {
            // 이미 쥔 채로 온 게 아니라면 락을 걸자~
            bool held = lock_held_by_current_thread(&filesys_lock);
            if(!held)
                lock_acquire(&filesys_lock);

            off_t n = file_read_at(p->file, kpage, p->read_bytes, p->ofs);

            if(!held)
                lock_release(&filesys_lock);
            
            if(n!= (off_t) p->read_bytes) // 다 읽히지 않않다면 fail 처리. 
            {
                frame_free(kpage);
                return false;
            }
            // 파일에서 읽은 부분의 뒷부분은 0으로 채움.
            memset((uint8_t *)kpage + p -> read_bytes, 0, p->zero_bytes);
            break;
        }

        case PAGE_ZERO:
            break;

        case PAGE_SWAP:
            swap_in(p->swap_slot, kpage);
            p->swap_slot = SWAP_ERROR; // 비웠으니 없음으로 표시
            break;
    }

    if(pagedir_get_page(t->pagedir, p->upage)!= NULL
       || !pagedir_set_page(t->pagedir, p->upage, kpage, p->writable))
    {
        frame_free(kpage);
        return false;
    }

    // SPT 갱신
    p->kpage = kpage;
    p->loaded = true;

    frame_unpin(kpage);
    return true;
}

bool
spt_pin_buffer(const void *buffer, size_t size)
{
    if(size == 0)   // 빈 버퍼라면
        return true; // 아무 것도 안 함
    
    // 버퍼의 첫 page와 마지막 page
    uint8_t *upage = pg_round_down(buffer);
    uint8_t *last = pg_round_down((const uint8_t *) buffer + size -1);

    for(; upage <= last; upage += PGSIZE)
    {
        struct page *p = spt_find(thread_current(), upage);
        if(p==NULL)
            return false;

        while(!frame_pin_page(p)) // pin할 때까지. 
        {
            if(!p->loaded && !spt_load(p))
                return false; // 프레임 부족, 파일 읽기 실패.
        }
    }
    return true;
}

void 
spt_unpin_buffer(const void *buffer, size_t size) // pin page들 unpin.
{
    if(size == 0)
        return;

    uint8_t *upage = pg_round_down(buffer);
    uint8_t *last = pg_round_down((const uint8_t *)buffer + size -1);

    for(; upage <= last; upage += PGSIZE)
    {
        struct page *p = spt_find(thread_current(), upage);
        if(p!= NULL && p->loaded)
            frame_unpin(p->kpage);
    }
}

bool
spt_is_stack_access(const void *addr, const void *esp)
{
    const uint8_t *a = addr;
    return a < (const uint8_t *) PHYS_BASE // 유저영역이고
        && a>= (const uint8_t *)PHYS_BASE - STACK_LIMIT // 스택 최대 크기 안이고
        && a>= (const uint8_t *) esp -32; // esp-32이상이면 .. 여기보다 아래는 스택 접근 x
}

bool
spt_grow_stack(const void *addr)
{
    struct page *p = spt_add_zero(pg_round_down(addr), true);
    return p != NULL && spt_load(p); // frame 부족 혹은 메모리 부족이면 false, 같은 페이지가 있으면 false
}