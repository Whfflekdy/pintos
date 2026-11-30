#include "userprog/process.h"
#include <debug.h>
#include <inttypes.h>
#include <round.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "userprog/gdt.h"
#include "userprog/pagedir.h"
#include "userprog/tss.h"
#include "filesys/directory.h"
#include "filesys/file.h"
#include "filesys/filesys.h"
#include "threads/flags.h"
#include "threads/init.h"
#include "threads/interrupt.h"
#include "threads/palloc.h"
#ifdef VM
#include "vm/frame.h" // for frame 함수들
#endif
#include "threads/thread.h"
#include "threads/vaddr.h"
#include "filesys/file.h" // for file_read(), file_write(), filesys_lock
#include "threads/malloc.h" // for malloc

static thread_func 
start_process NO_RETURN;
static bool 
load (const char *cmdline, void (**eip) (void), void **esp);
extern struct lock filesys_lock;

/* start_process에 넘길 정보 묶음 */
struct exec_info {
  char *fn_copy;                 /* 커맨드라인 복사본 */
  struct child_status *child;    /* 부모가 만든 상태 상자 */
};

/* Starts a new thread running a user program loaded from
   FILENAME.  The new thread may be scheduled (and may even exit)
   before process_execute() returns.  Returns the new process's
   thread id, or TID_ERROR if the thread cannot be created. */
tid_t
process_execute (const char *file_name) 
{
  //PANIC("!!! PROCESS_EXECUTE ENTERED !!!");
  char *fn_copy;
  tid_t tid;
  struct exec_info info;

  /* Make a copy of FILE_NAME.
     Otherwise there's a race between the caller and load(). */
  fn_copy = palloc_get_page (0);
  if (fn_copy == NULL)
    return TID_ERROR;
  strlcpy (fn_copy, file_name, PGSIZE);

  /* [6번] 스레드 이름은 첫 토큰만 */
  char thread_name[16];
  char *save_ptr;
  strlcpy (thread_name, file_name, sizeof thread_name);
  char *prog_name = strtok_r (thread_name, " ", &save_ptr);
  if (prog_name == NULL) {
    palloc_free_page (fn_copy);
    return TID_ERROR;
  }


  // struct child_status 동적 할당 및 초기화(필요한 크기만 할당하기 위해 malloc사용)
  struct child_status *child = malloc(sizeof(struct child_status));
  if(child == NULL){
    palloc_free_page(fn_copy);
    return TID_ERROR;
  }

  child->tid = TID_ERROR; // 나중에 채움
  child->exit_status = -1;
  child->is_exited = false;
  child->load_success = false;
  sema_init(&child->wait_sema, 0);
  sema_init(&child->load_sema, 0);

  list_push_back(&thread_current() ->child_list, &child->elem);
  
  info.fn_copy = fn_copy;
  info.child = child;

  // 자식 스레드 생성
  /* Create a new thread to execute FILE_NAME. */
  tid = thread_create (prog_name, PRI_DEFAULT, start_process, &info);
  
  // 스레드 생성 실패 여부 확인.
  if (tid == TID_ERROR){
    palloc_free_page (fn_copy);
    free(child);
    return TID_ERROR; 
  }
  child->tid = tid;
  sema_down(&child->load_sema);

  if(!child->load_success){
    list_remove(&child->elem);
    free(child);
    return TID_ERROR;
  }

  /*
  // 생성된 실제 tid를 child_status에 넣고,
  child->tid = tid;
  // 부모의 child_list에 등록
  struct thread *cur = thread_current();
  list_push_back(&cur->child_list, &child->elem);
  */
  // 자식이 메모리에 완전히 로드 될때까지 load_sema로 대기 */
  // 자식 스레드의 포인터를 안전하게 얻어오기 위해
  // thread_create 직후에 자식 스레드 구조체를 찾아 load_sema를 down 처리
  /*
  struct thread* t = get_child_thread(tid);
  if(t!= NULL){
    printf(">>> process_execute: AFTER thread_create, tid=%d\n", tid);
    sema_down(&t-> load_sema);

    // 로드 실패 시 처리
    if(!t -> load_success){
      // 리스트에서 제거하고 에러 처리
      list_remove(&child->elem);
      free(child);
      return TID_ERROR;
    }
  } */
  // load_sema, exit_sema를 사용할 때의 코드 
  // 생성이 성공하면 자식을 찾아 load sema_down 처리 진행.
  /* struct thread* t = get_child_thread(tid);
  if(t!= NULL){
    printf(">>> process_execute: AFTER thread_create, tid=%d\n", tid);
    sema_down(&t-> load_sema);

    // 로드 실패 시 처리
    if(!t -> load_success) return TID_ERROR;
  } */

  return tid;
}

/* A thread function that loads a user process and starts it
   running. */
static void
start_process (void *aux)
{
  // 이 함수의 시작부터 thread_current는 자식 프로세스가 됨~
  //printf(">>> START_PROCESS ENTERED <<<\n");
  struct exec_info *info = aux;
  char *file_name = info->fn_copy;
  struct child_status *child = info->child;
  struct thread *cur = thread_current();
  struct intr_frame if_;
  bool success;

  cur -> cp = child; // race 차단.

  /* Initialize interrupt frame and load executable. */
  memset (&if_, 0, sizeof if_);
  if_.gs = if_.fs = if_.es = if_.ds = if_.ss = SEL_UDSEG;
  if_.cs = SEL_UCSEG;
  if_.eflags = FLAG_IF | FLAG_MBS;
  // load 호출!!!
  success = load (file_name, &if_.eip, &if_.esp);

  palloc_free_page(file_name);
  child->load_success = success;
  if(!success){
    cur->cp =NULL;
    sema_up(&child->load_sema);
    thread_exit();
  }
  
  sema_up(&child->load_sema);
  /* 자식 구조체(현재는 본인)에 로드 성공 여부를 기록 */
 // thread_current()->load_success = success;

  /* load_sema를 UP 시켜서 부모를 깨움(엄마 저 로드 끝났어요~!) */
 // sema_up(&thread_current()->load_sema);

  /* If load failed, quit. */
  //palloc_free_page (file_name);
  //if (!success) 
  //  thread_exit ();
  
  /* Start the user process by simulating a return from an
     interrupt, implemented by intr_exit (in
     threads/intr-stubs.S).  Because intr_exit takes all of its
     arguments on the stack in the form of a `struct intr_frame',
     we just point the stack pointer (%esp) to our stack frame
     and jump to it. */
  asm volatile ("movl %0, %%esp; jmp intr_exit" : : "g" (&if_) : "memory");
  NOT_REACHED ();
}

/* Waits for thread TID to die and returns its exit status.  If
   it was terminated by the kernel (i.e. killed due to an
   exception), returns -1.  If TID is invalid or if it was not a
   child of the calling process, or if process_wait() has already
   been successfully called for the given TID, returns -1
   immediately, without waiting.

   This function will be implemented in problem 2-2.  For now, it
   does nothing. */
int
process_wait (tid_t child_tid UNUSED) 
{
  // while(1); //hex_dump()를 찍어보기 위함!!!

  struct thread *cur = thread_current();
  struct list_elem *e;
  struct child_status *child_st = NULL;

  // 부모의 child_list에서 tid를 가진 상자(child_status) 찾기
  for(e = list_begin(&cur->child_list); e!=list_end(&cur->child_list); 
      e = list_next(e)){
        struct child_status *st = list_entry(e, struct child_status, elem);
        if(st->tid == child_tid){
          child_st = st;
          break;
        }
      }
      if(child_st == NULL)
        return -1;

      sema_down(&child_st -> wait_sema);
      // 종료 상태 백업
      int exit_status = child_st->exit_status;

      list_remove(&child_st->elem);
      free(child_st);

  /*
  // process_wait()은 부모 스레드가 호출해서 실행하는 함수(thread_curent()는 부모)
  struct thread* child = get_child_thread(child_tid);
  // 실제로 child_list에 존재하는 자식인지 찾기
  if(child==NULL) 
    return TID_ERROR; // 없으면 에러 반환. 

  // 자식이 종료할 때까지 기다리기(wait_sema down)
  sema_down(&child -> wait_sema);
  // 자식의 exit status 백업하기
  int exit_status = child->exit_status;
  // 자식에게 사라져도 된다고 exit_sema up을 통해 알려주기.
  sema_up(&child -> exit_sema);
  // 자식 리스트에서 제거하고 exit status 리턴
  list_remove(&child->child_elem);*/
  return exit_status;
}

/* Free the current process's resources. */
void
process_exit (void)
{
  // 여기서의 thread_current()는 자식 스레드. 
  struct thread *cur = thread_current ();
  uint32_t *pd;

  // 시스템콜 도중 페이지 폴트로 죽었다면 lock을 쥔 채일 수 있다.
  if(lock_held_by_current_thread(&filesys_lock))
    lock_release(&filesys_lock);

  lock_acquire(&filesys_lock);
  for (int fd = 2; fd < FD_MAX; fd++)
  if (cur->fd_table[fd] != NULL)
    {
      file_close (cur->fd_table[fd]);
      cur->fd_table[fd] = NULL;
    }
  if (cur->exec_file != NULL)
    {
      file_close (cur->exec_file);   /* 내부에서 file_allow_write 호출됨 */
      cur->exec_file = NULL;
    }
  lock_release (&filesys_lock);

    // 부모가 준 상자(cp)가 있다면 정보 갱신 후 부모 깨우기
  if(cur -> cp != NULL){
    cur->cp->exit_status = cur->exit_status;
    cur->cp->is_exited = true;
    sema_up(&cur->cp->wait_sema);
  }

  /* Destroy the current process's page directory and switch back
     to the kernel-only page directory. */
  pd = cur->pagedir;
  if (pd != NULL) 
    {
      /* Correct ordering here is crucial.  We must set
         cur->pagedir to NULL before switching page directories,
         so that a timer interrupt can't switch back to the
         process page directory.  We must activate the base page
         directory before destroying the process's page
         directory, or our active page directory will be one
         that's been freed (and cleared). */

#ifdef VM
      // 해당 프로세스의 frame을 모두 반납
      // frame_free_all 함수 내부에서 cur->pagedir로 upage 매핑을 지우기 떄문에
      // cur->pagedir보다 먼저 해야 함.
      frame_free_all(cur);
#endif
      cur->pagedir = NULL;
      pagedir_activate (NULL);
      pagedir_destroy (pd);
    }
    // 페이지 디렉터리 등 자원 정리가 끝난 직후 세마포어 동기화 처리.


    /*
    if(cur->parent!= NULL){
      // 자식의 wait_sema 깨우고(엄마 저 이제 종료할게요!!)
      sema_up(&cur->wait_sema);
      // 자식의 exit_sema 잠재우기(엄마 아직 제 exit_status 안 가져가셨죠?? 조금 기다릴게요.)
      sema_down(&cur->exit_sema);
    }*/
}

/* Sets up the CPU for running user code in the current
   thread.
   This function is called on every context switch. */
void
process_activate (void)
{
  struct thread *t = thread_current ();

  /* Activate thread's page tables. */
  pagedir_activate (t->pagedir);

  /* Set thread's kernel stack for use in processing
     interrupts. */
  tss_update ();
}

/* We load ELF binaries.  The following definitions are taken
   from the ELF specification, [ELF1], more-or-less verbatim.  */

/* ELF types.  See [ELF1] 1-2. */
typedef uint32_t Elf32_Word, Elf32_Addr, Elf32_Off;
typedef uint16_t Elf32_Half;

/* For use with ELF types in printf(). */
#define PE32Wx PRIx32   /* Print Elf32_Word in hexadecimal. */
#define PE32Ax PRIx32   /* Print Elf32_Addr in hexadecimal. */
#define PE32Ox PRIx32   /* Print Elf32_Off in hexadecimal. */
#define PE32Hx PRIx16   /* Print Elf32_Half in hexadecimal. */

/* Executable header.  See [ELF1] 1-4 to 1-8.
   This appears at the very beginning of an ELF binary. */
struct Elf32_Ehdr
  {
    unsigned char e_ident[16];
    Elf32_Half    e_type;
    Elf32_Half    e_machine;
    Elf32_Word    e_version;
    Elf32_Addr    e_entry;
    Elf32_Off     e_phoff;
    Elf32_Off     e_shoff;
    Elf32_Word    e_flags;
    Elf32_Half    e_ehsize;
    Elf32_Half    e_phentsize;
    Elf32_Half    e_phnum;
    Elf32_Half    e_shentsize;
    Elf32_Half    e_shnum;
    Elf32_Half    e_shstrndx;
  };

/* Program header.  See [ELF1] 2-2 to 2-4.
   There are e_phnum of these, starting at file offset e_phoff
   (see [ELF1] 1-6). */
struct Elf32_Phdr
  {
    Elf32_Word p_type;
    Elf32_Off  p_offset;
    Elf32_Addr p_vaddr;
    Elf32_Addr p_paddr;
    Elf32_Word p_filesz;
    Elf32_Word p_memsz;
    Elf32_Word p_flags;
    Elf32_Word p_align;
  };

/* Values for p_type.  See [ELF1] 2-3. */
#define PT_NULL    0            /* Ignore. */
#define PT_LOAD    1            /* Loadable segment. */
#define PT_DYNAMIC 2            /* Dynamic linking info. */
#define PT_INTERP  3            /* Name of dynamic loader. */
#define PT_NOTE    4            /* Auxiliary info. */
#define PT_SHLIB   5            /* Reserved. */
#define PT_PHDR    6            /* Program header table. */
#define PT_STACK   0x6474e551   /* Stack segment. */

/* Flags for p_flags.  See [ELF3] 2-3 and 2-4. */
#define PF_X 1          /* Executable. */
#define PF_W 2          /* Writable. */
#define PF_R 4          /* Readable. */

static bool setup_stack (void **esp);
static bool validate_segment (const struct Elf32_Phdr *, struct file *);
static bool load_segment (struct file *file, off_t ofs, uint8_t *upage,
                          uint32_t read_bytes, uint32_t zero_bytes,
                          bool writable);

/* Loads an ELF executable from FILE_NAME into the current thread.
   Stores the executable's entry point into *EIP
   and its initial stack pointer into *ESP.
   Returns true if successful, false otherwise. */
bool
load (const char *file_name, void (**eip) (void), void **esp) 
{
  //printf("====LOAD ENTER====\n");
  //printf("file_name = [%s]\n", file_name);

  struct thread *t = thread_current ();
  struct Elf32_Ehdr ehdr;
  struct file *file = NULL;
  off_t file_ofs;
  bool success = false;
  int i;
  char *fn_copy = NULL;
  char *save_ptr;

  /* Allocate and activate page directory. */
  t->pagedir = pagedir_create ();
  if (t->pagedir == NULL)
    goto done;
  process_activate ();

  // TODO_1: parse file name
  // strtok_r은 원본을 바꾸므로 문자열 파싱하기 전에 원본 복사. 
  // fn_copy는 앞으로 실행 파일의 이름을 뜻함. 
  fn_copy = palloc_get_page(PAL_ZERO); // 4KB 물리페이지 할당 받고 내부를 0으로 채음.
  if(fn_copy==NULL) 
    goto done;
  strlcpy(fn_copy, file_name, PGSIZE);

  // 첫 문자열 파싱(실행 파일의 이름) ex. echo x의 echo
  strtok_r(fn_copy, " ", &save_ptr);

  // 파일을 여닫기 전 lock 설정
  lock_acquire(&filesys_lock);
  /* Open executable file. */
  file = filesys_open (fn_copy);
  //lock_release(&filesys_lock);

  if(file == NULL){
    printf("load: %s: open failed\n", fn_copy);
    goto done;
  }
  file_deny_write(file);

  if (file == NULL) 
    {
      printf ("load: %s: open failed\n", fn_copy);
      goto done; 
    }

  /* Read and verify executable header. */
  if (file_read (file, &ehdr, sizeof ehdr) != sizeof ehdr
      || memcmp (ehdr.e_ident, "\177ELF\1\1\1", 7)
      || ehdr.e_type != 2
      || ehdr.e_machine != 3
      || ehdr.e_version != 1
      || ehdr.e_phentsize != sizeof (struct Elf32_Phdr)
      || ehdr.e_phnum > 1024) 
    {
      printf ("load: %s: error loading executable\n", fn_copy);
      goto done; 
    }

  /* Read program headers. */
  file_ofs = ehdr.e_phoff;
  for (i = 0; i < ehdr.e_phnum; i++) 
    {
      struct Elf32_Phdr phdr;

      if (file_ofs < 0 || file_ofs > file_length (file))
        goto done;
      file_seek (file, file_ofs);

      if (file_read (file, &phdr, sizeof phdr) != sizeof phdr)
        goto done;
      file_ofs += sizeof phdr;
      switch (phdr.p_type) 
        {
        case PT_NULL:
        case PT_NOTE:
        case PT_PHDR:
        case PT_STACK:
        default:
          /* Ignore this segment. */
          break;
        case PT_DYNAMIC:
        case PT_INTERP:
        case PT_SHLIB:
          goto done;
        case PT_LOAD:
          if (validate_segment (&phdr, file)) 
            {
              bool writable = (phdr.p_flags & PF_W) != 0;
              uint32_t file_page = phdr.p_offset & ~PGMASK;
              uint32_t mem_page = phdr.p_vaddr & ~PGMASK;
              uint32_t page_offset = phdr.p_vaddr & PGMASK;
              uint32_t read_bytes, zero_bytes;
              if (phdr.p_filesz > 0)
                {
                  /* Normal segment.
                     Read initial part from disk and zero the rest. */
                  read_bytes = page_offset + phdr.p_filesz;
                  zero_bytes = (ROUND_UP (page_offset + phdr.p_memsz, PGSIZE)
                                - read_bytes);
                }
              else 
                {
                  /* Entirely zero.
                     Don't read anything from disk. */
                  read_bytes = 0;
                  zero_bytes = ROUND_UP (page_offset + phdr.p_memsz, PGSIZE);
                }
              if (!load_segment (file, file_page, (void *) mem_page,
                                 read_bytes, zero_bytes, writable))
                goto done;
            }
          else
            goto done;
          break;
        }
    }

  /* Set up stack. */
  // 유저 스택의 초기 위치를 잡음
  // (PHYS_BASE-PGSIZE)부터 PHYS_BASE까지의 공간에 페이지 할당
  // PHYS_BASE를 top으로 삼아서 %esp가 유저 스택 공간의 최상단 가리키도록. 
  //printf("===Before setup_stack====\n");

  if (!setup_stack (esp))
    goto done;

  //printf("===Setup_stack success====\n");
  
  // TODO_2: construct stack
    char *argv[64]; // 파싱된 문자열을 담을 배열 
    int argc = 0;
    char *arg_addr[64]; // 파싱된 문자열이 저장된 주소의 배열 (&argv[0], &argv[1], [2], ...)
    int len; // 반복문에서 각 argv[i]의 문자열 길이를 담을 변수.

    // 다시 한 번 file_name을 복사해서 \0을 지움.("echo x")
    strlcpy(fn_copy, file_name, PGSIZE);
    // argv에 하나씩 파싱해서 넣음.
    char *token = strtok_r(fn_copy, " ", &save_ptr);
    while(token!= NULL){
      argv[argc] = token;
      // arg_addr[argc] = &argv[argc];
      argc++;
      token = strtok_r(NULL, " ", &save_ptr);
    }

    /* PHYS_BASE부터 유저 스택을 한 칸 씩 내려가며 data 저장. */
    /* (1) |     argv[argc-1]     | */ // char[strlen(argv[i])];
    /*     |     argv[argc-2]     | */ // char[]
    /*     |         ...          | */ // char[]
    /*     |       argv[0]        | */ // char[]
    /* (2) |     <word align>     | */ // uint8_t (1바이트 타입)
    /* (3) |      NULL('\0')      | */ // char *
    /* (4) |     argv[argc-1]     | */ // char *
    /*     |     argv[argc-2]     | */ // char *
    /*     |         ...          | */ // char *
    /*     |       argv[0]        | */ // char *
    /* (5) |         argv         | */ // char **
    /* (6) |         argc         | */ // int 
    /* (7) |          0           | */ // void(*)() (ret addr)
    
    // (1) argv[i]에 적힌 문자열 저장
    for(int i=argc-1; i>=0; i--){
      // 스택 포인터 %esp를 argv[i]의 길이 만큼 내림. 
      len = strlen(argv[i])+1; // 문자열 길이 + '\0'
      *esp = (char *)*esp - len;
      // 해당 위치에 argv[i] 저장.((void *)형인 esp를 (char *)형으로 캐스팅)
      strlcpy((char *)*esp, argv[i], len);
      // 현재의 *esp를 arg_addr에 기록하여 문자열의 시작 주소 저장.
      arg_addr[i] = *esp;
    }
    // (2) word align 
    // %esp의 하위 두 비트만큼 %esp를 빼기.
    size_t padding = (unsigned int)*esp %4;
    *esp = (char*)*esp - padding;
    for(size_t i=0; i<padding; i++){
      // *esp를 char* 형으로 만들어서 i칸을 이동.
      // 해당 칸에 1바이트씩 0을 넣음. 
      *(uint8_t*)((char *)*esp +i) =0;
    }

    // (3) NULL (argv[argc])
    *esp = (char *)*esp -4;
    *(uint32_t*)*esp = 0; 

    // (4) argv[i] 저장
    for(int i = argc-1; i>=0; i--){
      *esp = (char*)*esp - 4;
      // 원래 *esp는 void* 형이다. 
      *(char **)*esp = arg_addr[i];
    } 
    // 현재의 %esp 저장해둠.((5)에서 쓰기 위함.)
    char *argv_zero_addr = *esp;

    // (5) argv 저장
    *esp = (char *)*esp -4;
    *(char **)*esp = argv_zero_addr;

    // (6) argc 저장
    *esp = (char*)*esp -4;
    *(uint32_t *)*esp = (uint32_t)argc;

    // (7) ret addr 저장
    *esp = (char*)*esp -4;
    *(uint32_t *)*esp = (uint32_t)0;

    //printf("==== STACK DEBUG REACHED! ====\n");
    //for (int i = 0; i < argc; i++) {
    //printf("arg_addr[%d]=%p, content = %s\n", i, arg_addr[i], arg_addr[i]);
    //}
    //printf("[USER STACK DUMP]\n");
    //hex_dump((uint32_t)*esp,
    //    *esp,
    //     (size_t)(PHYS_BASE - (uint32_t)*esp),
    //     true);
    //printf("==== STACK DEBUG FINISHED ====\n");
    /*
    printf("==== STACK DEBUG STARTED===");
    hex_dump((uint32_t )*esp, *esp, (size_t)(PHYS_BASE - (uint32_t)*esp), true);
    */

  /* Start address. */
  *eip = (void (*) (void)) ehdr.e_entry;

  success = true;

 done:
  /* We arrive here whether the load is successful or not. */
  if(fn_copy !=NULL)
    palloc_free_page(fn_copy);
  
  if(success)
    t->exec_file = file;
  else
    file_close (file);

  if(lock_held_by_current_thread(&filesys_lock))
    lock_release(&filesys_lock);
  return success;
}

/* load() helpers. */

static bool install_page (void *upage, void *kpage, bool writable);

/* Checks whether PHDR describes a valid, loadable segment in
   FILE and returns true if so, false otherwise. */
static bool
validate_segment (const struct Elf32_Phdr *phdr, struct file *file) 
{
  /* p_offset and p_vaddr must have the same page offset. */
  if ((phdr->p_offset & PGMASK) != (phdr->p_vaddr & PGMASK)) 
    return false; 

  /* p_offset must point within FILE. */
  if (phdr->p_offset > (Elf32_Off) file_length (file)) 
    return false;

  /* p_memsz must be at least as big as p_filesz. */
  if (phdr->p_memsz < phdr->p_filesz) 
    return false; 

  /* The segment must not be empty. */
  if (phdr->p_memsz == 0)
    return false;
  
  /* The virtual memory region must both start and end within the
     user address space range. */
  if (!is_user_vaddr ((void *) phdr->p_vaddr))
    return false;
  if (!is_user_vaddr ((void *) (phdr->p_vaddr + phdr->p_memsz)))
    return false;

  /* The region cannot "wrap around" across the kernel virtual
     address space. */
  if (phdr->p_vaddr + phdr->p_memsz < phdr->p_vaddr)
    return false;

  /* Disallow mapping page 0.
     Not only is it a bad idea to map page 0, but if we allowed
     it then user code that passed a null pointer to system calls
     could quite likely panic the kernel by way of null pointer
     assertions in memcpy(), etc. */
  if (phdr->p_vaddr < PGSIZE)
    return false;

  /* It's okay. */
  return true;
}

/* Loads a segment starting at offset OFS in FILE at address
   UPAGE.  In total, READ_BYTES + ZERO_BYTES bytes of virtual
   memory are initialized, as follows:

        - READ_BYTES bytes at UPAGE must be read from FILE
          starting at offset OFS.

        - ZERO_BYTES bytes at UPAGE + READ_BYTES must be zeroed.

   The pages initialized by this function must be writable by the
   user process if WRITABLE is true, read-only otherwise.

   Return true if successful, false if a memory allocation error
   or disk read error occurs. */
static bool
load_segment (struct file *file, off_t ofs, uint8_t *upage,
              uint32_t read_bytes, uint32_t zero_bytes, bool writable) 
{
  ASSERT ((read_bytes + zero_bytes) % PGSIZE == 0);
  ASSERT (pg_ofs (upage) == 0);
  ASSERT (ofs % PGSIZE == 0);

  file_seek (file, ofs);
  while (read_bytes > 0 || zero_bytes > 0) 
    {
      /* Calculate how to fill this page.
         We will read PAGE_READ_BYTES bytes from FILE
         and zero the final PAGE_ZERO_BYTES bytes. */
      size_t page_read_bytes = read_bytes < PGSIZE ? read_bytes : PGSIZE;
      size_t page_zero_bytes = PGSIZE - page_read_bytes;

      /* Get a page of memory */
      // frame table로 user frame을 받음. 
#ifdef VM
      uint8_t *kpage = frame_alloc(0, upage);
#else
      uint8_t *kpage = palloc_get_page(PAL_USER);
#endif
      if(kpage== NULL)
        return false;
      
      /* Load this page */
      if(file_read(file, kpage, page_read_bytes)!= (int) page_read_bytes)
      {
#ifdef VM
        // 실패
        frame_free(kpage);
#else
        palloc_free_page(kpage);
#endif
        return false;
      }
      // 읽었다면 나며지 부분은 0으로 
      memset(kpage + page_read_bytes, 0, page_zero_bytes);

      /* Add the page to the process's addr space*/
      if(!install_page(upage, kpage, writable))
      {
#ifdef VM
        // 프레임 정리(매핑 실패)
        frame_free(kpage);
#else
        palloc_free_page(kpage);
#endif
        return false;
      }
#ifdef VM
        // 이제 evict해도 되므로 pin 해제
      frame_unpin(kpage);
#endif

//      /* Get a page of memory. */
//      uint8_t *kpage = palloc_get_page (PAL_USER);
//      if (kpage == NULL)
//        return false;
//
//      /* Load this page. */
//      if (file_read (file, kpage, page_read_bytes) != (int) page_read_bytes)
//        {
//          palloc_free_page (kpage);
//          return false; 
//        }
//      memset (kpage + page_read_bytes, 0, page_zero_bytes);
//
//      /* Add the page to the process's address space. */
//      if (!install_page (upage, kpage, writable)) 
//        {
//          palloc_free_page (kpage);
//          return false; 
//        }
//
      /* Advance. */
      
      read_bytes -= page_read_bytes;
      zero_bytes -= page_zero_bytes;
      upage += PGSIZE;
    }
  return true;
}

/* Create a minimal stack by mapping a zeroed page at the top of
   user virtual memory. */
   // 유저 프로그램이 실행될 때 사용할 '유저 스택'을 메모리에 최초로 할당하고 초기화하는 함수.
static bool
setup_stack (void **esp) 
{
  uint8_t *kpage;
  bool success = false;

#ifdef VM
  // 스택의 frame을 frame table에서 할당.
  kpage = frame_alloc(PAL_ZERO, ((uint8_t *)PHYS_BASE)-PGSIZE);
#else
  // 스택으로 사용할 4KB의 메모리 한 페이지를 할당 받음.
  kpage = palloc_get_page (PAL_USER | PAL_ZERO);
#endif
  if (kpage != NULL) 
    {
      // 할당받은 물리 페이지를 유저의 가상 주소 공간의 최상단에 배치.
      success = install_page (((uint8_t *) PHYS_BASE) - PGSIZE, kpage, true);
      // %esp 레지스터가 스택의 top을 가리키도록 설정.
      if (success)
        {  
          *esp = PHYS_BASE; 
#ifdef VM
          frame_unpin(kpage);
#endif
        }
      else
#ifdef VM
        frame_free(kpage); // 연결 실패이므로 프레임 해제
#else
        palloc_free_page (kpage);
#endif
    }
  return success;
}

/* Adds a mapping from user virtual address UPAGE to kernel
   virtual address KPAGE to the page table.
   If WRITABLE is true, the user process may modify the page;
   otherwise, it is read-only.
   UPAGE must not already be mapped.
   KPAGE should probably be a page obtained from the user pool
   with palloc_get_page().
   Returns true on success, false if UPAGE is already mapped or
   if memory allocation fails. */
static bool
install_page (void *upage, void *kpage, bool writable)
{
  struct thread *t = thread_current ();

  /* Verify that there's not already a page at that virtual
     address, then map our page there. */
  return (pagedir_get_page (t->pagedir, upage) == NULL
          && pagedir_set_page (t->pagedir, upage, kpage, writable));
}
