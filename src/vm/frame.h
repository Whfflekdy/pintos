#ifndef VM_FRAME_H
#define VM_FRAME_H

#include <list.h>
#include <stdbool.h>
#include "threads/palloc.h"
#include "threads/thread.h"

struct page;

/* Frame Table entry로 Physical frame마다 하나 */
struct frame
{
    void *kpage;            /* frame. palloc이 준 커널 주소 */
    void *upage;            /* VAS에서의 유저 페이지 */
    struct thread *owner;   /* 이 frame을 쓰는 스레드 */
    bool pinned;            /* true면 eviction 금지(사용중이므로 victim으로 선정하지 않고 건너뜀) */
    struct list_elem elem;  /* frame_list 원소 */ 
    struct page * page;
};

void frame_init(void);
void *frame_alloc(enum palloc_flags flags, struct page *p);
void frame_free(void *kpage);
bool frame_pin_page(struct page *p);
void frame_unpin(void *kpage);
void frame_free_all(struct thread* owner);

#endif