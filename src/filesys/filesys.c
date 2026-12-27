#include "filesys/filesys.h"
#include <debug.h>
#include <stdio.h>
#include <string.h>
#include "filesys/file.h"
#include "filesys/free-map.h"
#include "filesys/inode.h"
#include "filesys/directory.h"
#include "threads/thread.h"
#include "threads/malloc.h"

/* Partition that contains the file system. */
struct block *fs_device;

static void do_format (void);

/* Initializes the file system module.
   If FORMAT is true, reformats the file system. */
void
filesys_init (bool format) 
{
  fs_device = block_get_role (BLOCK_FILESYS);
  if (fs_device == NULL)
    PANIC ("No file system device found, can't initialize file system.");

  inode_init ();
  free_map_init ();

  if (format) 
    do_format ();

  free_map_open ();
}

/* Shuts down the file system module, writing any unwritten data
   to disk. */
void
filesys_done (void) 
{
  free_map_close ();
}


static bool
parse_path(const char *path, struct dir **dirp, char name[NAME_MAX +1])
{
  struct thread *cur = thread_current();
  struct dir *dir;
  char *copy, *token, *next, *save;
  bool ok = false;

  *dirp = NULL;
  if(path == NULL || *path == '\0') // 빈 이름
    return false;
  
  copy = malloc(strlen(path)+1);
  if(copy==NULL)
    return false;
  strlcpy(copy, path, strlen(path)+1);

  if(path[0]=='/' || cur->cwd==NULL)
    dir = dir_open_root();
  else
    dir = dir_reopen(cur->cwd);
  if(dir==NULL)
    goto done;
  
  token = strtok_r(copy, "/", &save);
  if(token == NULL)
  {
    strlcpy(name, ".", NAME_MAX+1);
    ok = true;
    goto done;
  }
  // next가 있으면 token은 중간 디렉터리이므로 들어간다. 없다면 token이 마지막 깊이이다.  
  for(next=strtok_r(NULL, "/", &save); next!=NULL;
      token = next, next = strtok_r(NULL, "/", &save))
      {
        struct inode *inode = NULL;
        if(!dir_lookup(dir, token, &inode))
          goto done;
        if(!inode_is_dir(inode)) // 파일 밑으로는 들어가지 못함. 
          {
            inode_close(inode);
            goto done;
          }
        dir_close(dir);
        dir = dir_open(inode);
        if(dir== NULL)
          goto done;
      }
    
      if(strlen(token)>NAME_MAX)
        goto done;
      strlcpy(name, token, NAME_MAX+1);
      ok = true;
  done:
      free(copy);
      if(ok)
        *dirp = dir; // 호출자가 dir_close 호출 필요. 
      else
        dir_close(dir);
      return ok;
}

bool
filesys_create(const char *path, off_t initial_size, bool is_dir)
{
  block_sector_t inode_sector = 0;
  struct dir *dir;
  char name[NAME_MAX+1];
  bool success;

  if(!parse_path(path, &dir, name))
    return false;

  // dir_add의 경우 같은 이름이 있으면 실패
  success = (free_map_allocate(1, &inode_sector)
             && inode_create(inode_sector, initial_size, is_dir)
             && dir_add(dir, name, inode_sector));
  if(!success && inode_sector != 0)
    free_map_release(inode_sector, 1);
  
  if(success && is_dir)
    {
      struct dir *new_dir = dir_open(inode_open(inode_sector));
      success = (new_dir!= NULL
                 && dir_add(new_dir, ".", inode_sector)
                 && dir_add(new_dir, "..",
                            inode_get_inumber(dir_get_inode(dir))));
      dir_close(new_dir);
    }
  dir_close(dir);
  return success;
}

struct file *
filesys_open(const char *path)
{
  struct dir *dir;
  struct inode *inode = NULL;
  char name[NAME_MAX +1];

  if(!parse_path(path, &dir, name))
    return NULL;
  dir_lookup(dir, name, &inode); 
  dir_close(dir);
  return file_open(inode); // inode가 NULL 이면 NULL을 반환한다. 
}

bool
filesys_remove(const char *path)
{
  struct dir *dir;
  char name[NAME_MAX+1];
  bool success;

  if(!parse_path(path, &dir, name))
    return false;
  success = strcmp(name, ".") && strcmp(name, "..")
            && dir_remove(dir, name);
  dir_close(dir);
  return success;
}

// cwd를 PATH로 바꾸는 함수. 
bool 
filesys_chdir(const char *path)
{
  struct dir *dir;
  struct inode *inode = NULL;
  char name[NAME_MAX+1];
  struct thread *cur = thread_current();

  if(!parse_path(path, &dir, name))
    return false;
  dir_lookup(dir, name, &inode);
  dir_close(dir);

  if(inode==NULL || !inode_is_dir(inode)) // NULL일 때는 가만히 있음. 
    {
      inode_close(inode);
      return false;
    }
  dir_close(cur->cwd); // 이전 cwd를 닫기
  cur->cwd = dir_open(inode);
  return cur->cwd!= NULL;
}

/* Creates a file named NAME with the given INITIAL_SIZE.
   Returns true if successful, false otherwise.
   Fails if a file named NAME already exists,
   or if internal memory allocation fails. */
/*bool
filesys_create (const char *name, off_t initial_size) 
{
  block_sector_t inode_sector = 0;
  struct dir *dir = dir_open_root ();
  bool success = (dir != NULL
                  && free_map_allocate (1, &inode_sector)
                  && inode_create (inode_sector, initial_size)
                  && dir_add (dir, name, inode_sector));
  if (!success && inode_sector != 0) 
    free_map_release (inode_sector, 1);
  dir_close (dir);

  return success;
}*/

/* Opens the file with the given NAME.
   Returns the new file if successful or a null pointer
   otherwise.
   Fails if no file named NAME exists,
   or if an internal memory allocation fails. */
/*struct file *
filesys_open (const char *name)
{
  struct dir *dir = dir_open_root ();
  struct inode *inode = NULL;

  if (dir != NULL)
    dir_lookup (dir, name, &inode);
  dir_close (dir);

  return file_open (inode);
}
*/
/* Deletes the file named NAME.
   Returns true if successful, false on failure.
   Fails if no file named NAME exists,
   or if an internal memory allocation fails. */
/*bool
filesys_remove (const char *name) 
{
  struct dir *dir = dir_open_root ();
  bool success = dir != NULL && dir_remove (dir, name);
  dir_close (dir); 

  return success;
}
*/
/* Formats the file system. */
static void
do_format (void)
{
  printf ("Formatting file system...");
  free_map_create ();
  if (!dir_create (ROOT_DIR_SECTOR, 16))
    PANIC ("root directory creation failed");
  /* 루트에도 "."과 ".."을 넣기. 루트의 부모는 자기 자신 */
  {
    struct dir *root = dir_open_root ();
    if (root == NULL
        || !dir_add (root, ".", ROOT_DIR_SECTOR)
        || !dir_add (root, "..", ROOT_DIR_SECTOR))
      PANIC ("root directory . / .. creation failed");
    dir_close (root);
  }
  free_map_close ();
  printf ("done.\n");
}
