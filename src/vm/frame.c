#include "vm/frame.h"
#include <debug.h>
#include "threads/malloc.h"
#include "threads/synch.h"
#include "threads/vaddr.h" // for PGSIZE
#include "userprog/pagedir.h"
#include "vm/spt.h" // for p-> ..
#include "vm/swap.h"// for swap_out()
#include <string.h> // for memset()

static struct list frame_list;
static struct lock frame_lock;

static struct list_elem *clock_hand; // 다음에 검사할 frame element 가리킴. 

static struct frame *
frame_find(void *kpage) /* 호출할 때에 frame_lock을 쥐고 호출한다. */
{
    struct list_elem *e;
    for(e = list_begin(&frame_list); e!= list_end(&frame_list); e = list_next(e))
    {
        struct frame *f = list_entry(e, struct frame, elem);
        if(f->kpage == kpage) /* 찾고 있는 프레임인지 확인 */
            return f;
    }
    return NULL;
}

static void
frame_remove(struct frame *f)
{
    if(clock_hand == &f->elem)
        clock_hand = list_next(clock_hand); // 한 칸 옮겨두고 지움. 
    list_remove(&f->elem);
}

// second chance 방식
static struct frame *
pick_victim(void)
{
    size_t n = list_size(&frame_list); // 현재 frame 개수
    size_t i;

    // 두 바퀴 순환
    for(i=0; i<2*n; i++)
    {
        // 바늘이 초기값인 NULL이거나, 리스트 끝에 도달했다면 맨 앞으로 이동시킴(빙글뱅글 돌도록)
        if(clock_hand == NULL || clock_hand == list_end(&frame_list))
            clock_hand = list_begin(&frame_list);

        struct frame *f = list_entry(clock_hand, struct frame, elem); // 바늘이 가리키는 칸 꺼내고
        clock_hand = list_next(clock_hand); // 바늘은 한 칸 이동시킴

        if(f->pinned) // pinned이면 건드리지 x
            continue;

        uint32_t *pd = f->owner->pagedir;
        if(pagedir_is_accessed(pd, f->upage))
        {
            // access bit이 1이면
            pagedir_set_accessed(pd, f->upage, false); // 0으로 바꿔두고 넘김
            continue;
        }

        return f; // 바늘이 한 바퀴 도는 동안 아무도 사용하지 않았다면 victim이다. 
    }
    return NULL; // 두 바퀴 돌아도 못 찾으면.. 
}

// 필요할 시 victim frame을 swap out하고, 비워진 프레임 반환
static void *
evict(void)
{
    struct frame *f = pick_victim();
    if(f== NULL)
        PANIC("evict: no evictable frame(all pinned)");

    struct page *p = f->page;
    uint32_t *pd = f->owner->pagedir;

    p->loaded = false;
    p->kpage = NULL;

    pagedir_clear_page(pd, f->upage);

    bool dirty = pagedir_is_dirty(pd, f->upage);

    if(p->type != PAGE_FILE || dirty) // PAGE_FILE이 아니거나 수정됨 -> swap out해야 함.
    {
        p->swap_slot = swap_out(f->kpage);
        p->type = PAGE_SWAP;
    }

    void *kpage = f->kpage;
    frame_remove(f);
    free(f);
    return kpage;
}

// 부팅 때 threads/init.c에서 한 번 호출하여 리스트와 lock을 초기화. 
void
frame_init(void) 
{
    list_init(&frame_list);
    lock_init(&frame_lock);
    clock_hand = NULL;
}

/* upage에 쓰기 위한 user frame을 하나 할당하고 frame table에 등록하는 함수 */
void*
frame_alloc(enum palloc_flags flags, struct page *p)
{
    struct frame *f = malloc (sizeof *f);
    if(f== NULL)
        return NULL;
    // frame_list를 수정하기 전에 lock.
    lock_acquire(&frame_lock);
    // 4KB 할당(physical frame)
    void *kpage = palloc_get_page(PAL_USER|flags);
    if(kpage == NULL)
    {
        kpage = evict();

        if(flags & PAL_ZERO)
            memset(kpage, 0, PGSIZE); // evict frame도 PAL_ZERO 적용
    }
    // entry에 기록
    f->kpage = kpage;
    f->upage = p->upage;    /* 이 frame이 매핑될 유저 주소 */
    f->page = p;
    f->owner = thread_current();    /* 지금 이 함수를 부른 스레드가 주인이다. */
    f->pinned = true;
    list_push_back(&frame_list, &f->elem);
    
    lock_release(&frame_lock); // 리스트 수정 후 lock 반납
    return kpage;
}

/* frame 한 개를 반납. f에서 지우고, PAS에 할당된 공간도 해제 
   pagedir 정리는 caller에서 처리 */
void frame_free(void *kpage)
{
    lock_acquire(&frame_lock); // 
    struct frame *f = frame_find(kpage);
    ASSERT(f!=NULL); // 없는 frame을 free하려 하면 멈추기
    frame_remove(f);
    palloc_free_page(f->kpage);
    free(f); // kpage를 해제하고 f를 해제.
    lock_release(&frame_lock);
}

bool 
frame_pin_page(struct page *p) // p가 메모리에 있다면 pin
{
    bool ok = false;
    lock_acquire(&frame_lock);
    if(p->loaded)
    {
        struct frame *f = frame_find(p->kpage);
        if(f!=NULL && f->page == p)
        {
            f->pinned = true;
            ok = true;
        }
    }
    lock_release(&frame_lock);
    return ok;
}

/* pin을 해제하는 함수 -> 해당 프레임이 eviction 후보가 됨 */
void 
frame_unpin(void *kpage)
{
    lock_acquire(&frame_lock);
    struct frame *f = frame_find(kpage);
    if(f!= NULL)
        f->pinned = false;
    lock_release(&frame_lock);
}

/* 프로세스 종료 시 owner의 프레임을 전부 해제 
   process_exit()에서 cur->pagedir = NULL 전에 호출
   (pagedir_destroy()는 present인 page를 palloc_free_page()로 직접 해제하기 때문에
   매핑을 먼저 지워야 같은 프레임을 한 번만 해제하게 됨) */
void 
frame_free_all(struct thread *owner)
{
    lock_acquire(&frame_lock);
    struct list_elem *e = list_begin(&frame_list);
    while(e!= list_end(&frame_list))
    {
        struct frame *f = list_entry(e, struct frame, elem);
        e = list_next(e); /* remove와 free를 하기 전에 다음 elem을 먼저 복사해 둠 */
        if(f->owner == owner)
        {
            // PTE에서 usage 매핑을 지움(pagedir_destroy가 건드릴 수 없도록)
            pagedir_clear_page(owner->pagedir, f->upage);
            // f에서 제거하고 frame 해제, f 해제
            frame_remove(f);
            palloc_free_page(f->kpage);
            free(f);
        }
    }
    lock_release(&frame_lock);
}