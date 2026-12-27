#ifndef THREADS_THREAD_H
#define THREADS_THREAD_H
#define FD_MAX 128 // 프로세스당 동시에 열 수 있는 최대 파일 개수.

#include <debug.h>
#include <list.h>
#include <stdint.h>
#ifdef VM
#include <hash.h> // for SPT
#endif
#include "threads/synch.h"

#ifndef USERPROG
extern bool thread_prior_aging;
#endif

/* States in a thread's life cycle. */
enum thread_status
  {
    THREAD_RUNNING,     /* Running thread. */
    THREAD_READY,       /* Not running but ready to run. */
    THREAD_BLOCKED,     /* Waiting for an event to trigger. */
    THREAD_DYING        /* About to be destroyed. */
  };

/* Thread identifier type.
   You can redefine this to whatever type you like. */
typedef int tid_t;
#define TID_ERROR ((tid_t) -1)          /* Error value for tid_t. */

/* Thread priorities. */
#define PRI_MIN 0                       /* Lowest priority. */
#define PRI_DEFAULT 31                  /* Default priority. */
#define PRI_MAX 63                      /* Highest priority. */

struct child_status{
   tid_t tid;
   int exit_status;
   bool is_exited;

   struct semaphore wait_sema;// 자식 종료 대기용
   struct semaphore load_sema;// 자식 로드 대기용
   bool load_success; // 자식의 로드 성공 여부
   struct list_elem elem; // 부모의 child_list에 연결하기 위한 리스트 요소
};
/* A kernel thread or user process.

   Each thread structure is stored in its own 4 kB page.  The
   thread structure itself sits at the very bottom of the page
   (at offset 0).  The rest of the page is reserved for the
   thread's kernel stack, which grows downward from the top of
   the page (at offset 4 kB).  Here's an illustration:

        4 kB +---------------------------------+
             |          kernel stack           |
             |                |                |
             |                |                |
             |                V                |
             |         grows downward          |
             |                                 |
             |                                 |
             |                                 |
             |                                 |
             |                                 |
             |                                 |
             |                                 |
             |                                 |
             +---------------------------------+
             |              magic              |
             |                :                |
             |                :                |
             |               name              |
             |              status             |
        0 kB +---------------------------------+

   The upshot of this is twofold:

      1. First, `struct thread' must not be allowed to grow too
         big.  If it does, then there will not be enough room for
         the kernel stack.  Our base `struct thread' is only a
         few bytes in size.  It probably should stay well under 1
         kB.

      2. Second, kernel stacks must not be allowed to grow too
         large.  If a stack overflows, it will corrupt the thread
         state.  Thus, kernel functions should not allocate large
         structures or arrays as non-static local variables.  Use
         dynamic allocation with malloc() or palloc_get_page()
         instead.

   The first symptom of either of these problems will probably be
   an assertion failure in thread_current(), which checks that
   the `magic' member of the running thread's `struct thread' is
   set to THREAD_MAGIC.  Stack overflow will normally change this
   value, triggering the assertion. */
/* The `elem' member has a dual purpose.  It can be an element in
   the run queue (thread.c), or it can be an element in a
   semaphore wait list (synch.c).  It can be used these two ways
   only because they are mutually exclusive: only a thread in the
   ready state is on the run queue, whereas only a thread in the
   blocked state is on a semaphore wait list. */
struct thread
  {
    /* Owned by thread.c. */
    tid_t tid;                          /* Thread identifier. */
    enum thread_status status;          /* Thread state. */
    char name[16];                      /* Name (for debugging purposes). */
    uint8_t *stack;                     /* Saved stack pointer. */
    int priority;                       /* Priority. */
    struct list_elem allelem;           /* List element for all threads list. */

    /* Shared between thread.c and synch.c. */
    struct list_elem elem;              /* List element. */

// 유저 프로그램 전용 필드
#ifdef USERPROG
    /* Owned by userprog/process.c. */
    uint32_t *pagedir;                  /* Page directory. */

#ifdef VM
    /* SPT field = 이 스레드의 유효한 page, 데이터의 위치(hash table 사용) */
   
    struct hash spt;
    void *esp; // syscall에 들어올 때의 유저 esp. (stack growth)
#endif

    // 부모-자식, 동기화 관련 필드들
    struct thread *parent;              /* 부모 프로세스 포인터(자식이 종료된 후 부모를 깨울 때의 역참조를 위해) */
    //struct list child_list;             /* 생성한 자식 프로세스들의 리스트(wait(child_pid)호출 시에 실제 자식인지 확인하고 관리하기 위해) */
    struct list child_list;               /* 생성한 자식들의 'struct child_status' 리스트 */
    struct child_status *cp;              /* 자신이 속한 상태 상자(struct child_status)를 가리키는 포인터 (Child Pointer)*/
    // wait으로 반환할 자식의 종료 코드
    int exit_status;                    /* 자식이 종료될 때 부모에게 전달할 종료 상태 */


    // file descriptor 관리 관련 필드들

    // 특정 fd로 파일 객체를 매핑하기 위한 fd table
    struct file *fd_table[FD_MAX];
    struct file *exec_file; /* 실행줄인 파일 (쓰기 금지)*/
    struct dir *cwd;        /* 현재 작업 디렉터리. NULL이면 루트 디렉터리. */
#endif
   // Alarm Clock 관련 필드의 경우 
   // threads 빌드(USERPROG 없음)와 userprog 빌드 모두에 써야 하기에 
   // #ifdef USERPROG 바깥에 둔다.

   /* Alarm Clock 관련 필드 */
    int64_t wakeup_tick; // wakeup을 할 tick 절대 시각(몇 번째 tick에 깰지)
    struct list_elem sleep_elem; // sleep queue의 노드로 들어갈 list_elem

    /* Owned by thread.c. */
    unsigned magic;                     /* Detects stack overflow. */
  };

/* If false (default), use round-robin scheduler.
   If true, use multi-level feedback queue scheduler.
   Controlled by kernel command-line option "-o mlfqs". */
extern bool thread_mlfqs;

void thread_init (void);
void thread_start (void);

void thread_tick (void);
void thread_print_stats (void);

typedef void thread_func (void *aux);
tid_t thread_create (const char *name, int priority, thread_func *, void *);

void thread_block (void);
void thread_unblock (struct thread *);

struct thread *thread_current (void);
tid_t thread_tid (void);
const char *thread_name (void);
/* 추가 구현 함수 */
// (userprog/process.c의 process_execute()에서 tid를 통해 스레드 구조체에 접근하기 위함)
struct thread *get_thread(tid_t tid);

struct child_status *get_child_status(tid_t child_tid);

void thread_exit (void) NO_RETURN;
void thread_yield (void);

/* Performs some operation on thread t, given auxiliary data AUX. */
typedef void thread_action_func (struct thread *t, void *aux);
void thread_foreach (thread_action_func *, void *);

int thread_get_priority (void);
void thread_set_priority (int);

void thread_sleep (int64_t);
void thread_wake_up(void);
bool thread_priority_greater(const struct list_elem *a, 
                             const struct list_elem *b, void *aux);
void thread_check_preempt (void);

#ifndef USERPROG
void thread_aging(void);
#endif

int thread_get_nice (void);
void thread_set_nice (int);
int thread_get_recent_cpu (void);
int thread_get_load_avg (void);

#endif /* threads/thread.h */
