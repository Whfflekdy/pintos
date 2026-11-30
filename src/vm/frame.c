#include "vm/frame.h"
#include <debug.h>
#include "threads/malloc.h"
#include "threads/synch.h"
#include "userprog/pagedir.h"
#include <string.h> // for memset()

static struct list frame_list;
static struct lock frame_lock;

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

// 부팅 때 threads/init.c에서 한 번 호출하여 리스트와 lock을 초기화. 
void
frame_init(void)
{
    list_init(&frame_list);
    lock_init(&frame_lock);
}

/* upage에 쓰기 위한 user frame을 하나 할당하고 frame table에 등록하는 함수 */
void*
frame_alloc(enum palloc_flags flags, void *upage)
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
        /* 빈 frame이 없음
           TODO 4단계: 여기서 victim을 골라서 쫒아내고, 비워진 frame을 재사용한다.
           지금은 swap이 없으니 실패로 처리 */
        lock_release(&frame_lock); /* 쫒겨나기 전에 lock 반납 (안 하면 다음 스레드가 영원히 못 쥠)*/
        free(f); // 반납해서 leak 방지.
        return NULL;
    }
    // entry에 기록
    f->kpage = kpage;
    f->upage = upage;    /* 이 frame이 매핑될 유저 주소 */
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
    list_remove(&f->elem);
    palloc_free_page(f->kpage);
    free(f); // kpage를 해제하고 f를 해제.
    lock_release(&frame_lock);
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
            list_remove(&f->elem);
            palloc_free_page(f->kpage);
            free(f);
        }
    }
    lock_release(&frame_lock);
}