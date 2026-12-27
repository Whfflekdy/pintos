#include "filesys/inode.h"
#include <list.h>
#include <debug.h>
#include <round.h>
#include <string.h>
#include "filesys/filesys.h"
#include "filesys/free-map.h"
#include "threads/malloc.h"

/* Identifies an inode. */
#define INODE_MAGIC 0x494e4f44
#define DIRECT_CNT 123
#define PTRS_PER_SECTOR (BLOCK_SECTOR_SIZE / sizeof(block_sector_t)) /* 128 */

static char zeros[BLOCK_SECTOR_SIZE];

/* On-disk inode.
   Must be exactly BLOCK_SECTOR_SIZE bytes long. */
struct inode_disk
  {
    //block_sector_t start;               /* First data sector. */
    block_sector_t direct[DIRECT_CNT]; // 데이터 블록 128개를 바로 가리킴
    block_sector_t indirect;           // direct 블록 128개가 든 블록.
    block_sector_t doubly_indirect;    // indirect블록 128개가 든 블록.
    off_t length;                       /* File size in bytes. */
    unsigned magic;                     /* Magic number. */
    //uint32_t unused[125];               /* Not used. */
    uint32_t is_dir;                    // 디렉터리라면 1.
  };

// 섹터 하나 할당 후 0으로 채우는 함수(실패 시 false)
static bool
alloc_zeroed(block_sector_t *sector)
{
  if(!free_map_allocate(1,sector))
    return false;
  block_write(fs_device, *sector, zeros);
  return true;
}

/* TABLE이 가리키는 인덱스 블록의 I번째 칸을 돌려주는 함수
   ALLOC이면 인덱스 블록이나 그 칸이 비어 있을 때 새로 할당하고, 실패 혹은 없음이면 0 */
static block_sector_t
table_get (block_sector_t *table, size_t i, bool alloc)
{
  block_sector_t *entries, result;

  if (*table == 0 && (!alloc || !alloc_zeroed (table)))
    return 0;

  entries = malloc (BLOCK_SECTOR_SIZE);
  if (entries == NULL)
    return 0;
  block_read (fs_device, *table, entries);
  if (entries[i] == 0 && alloc && alloc_zeroed (&entries[i]))
    block_write (fs_device, *table, entries);
  result = entries[i];
  free (entries);
  return result;
}

/* 파일의 IDX번째 데이터 블록의 섹터 번호. ALLOC이면 없을 때 할당. 실패/없음이면 0. */
static block_sector_t
index_to_sector (struct inode_disk *d, size_t idx, bool alloc)
{
  if (idx < DIRECT_CNT)
    {
      if (d->direct[idx] == 0 && alloc)
        alloc_zeroed (&d->direct[idx]);
      return d->direct[idx];
    }
  idx -= DIRECT_CNT;
  if (idx < PTRS_PER_SECTOR)
    return table_get (&d->indirect, idx, alloc);
  idx -= PTRS_PER_SECTOR;
  if (idx < PTRS_PER_SECTOR * PTRS_PER_SECTOR)
    {
      block_sector_t l2 = table_get (&d->doubly_indirect,
                                     idx / PTRS_PER_SECTOR, alloc);
      if (l2 == 0)
        return 0;
      return table_get (&l2, idx % PTRS_PER_SECTOR, alloc);
    }
  return 0;
}

/* 인덱스 블록 TABLE과 그 아래 블록을 모두 해제. DEPTH 2면 칸들이 또 인덱스 블록 */
static void
free_table (block_sector_t table, int depth)
{
  block_sector_t *entries;
  size_t i;

  if (table == 0)
    return;
  entries = malloc (BLOCK_SECTOR_SIZE);
  if (entries != NULL)
    {
      block_read (fs_device, table, entries);
      for (i = 0; i < PTRS_PER_SECTOR; i++)
        if (entries[i] != 0)
          {
            if (depth == 2)
              free_table (entries[i], 1);
            else
              free_map_release (entries[i], 1);
          }
      free (entries);
    }
  free_map_release (table, 1);
}

/* 파일의 모든 데이터 블록과 인덱스 블록 해제 */
static void
free_all (struct inode_disk *d)
{
  size_t i;
  for (i = 0; i < DIRECT_CNT; i++)
    if (d->direct[i] != 0)
      free_map_release (d->direct[i], 1);
  free_table (d->indirect, 1);
  free_table (d->doubly_indirect, 2);
}

/* Returns the number of sectors to allocate for an inode SIZE
   bytes long. */
static inline size_t
bytes_to_sectors (off_t size)
{
  return DIV_ROUND_UP (size, BLOCK_SECTOR_SIZE);
}

/* In-memory inode. */
struct inode 
  {
    struct list_elem elem;              /* Element in inode list. */
    block_sector_t sector;              /* Sector number of disk location. */
    int open_cnt;                       /* Number of openers. */
    bool removed;                       /* True if deleted, false otherwise. */
    int deny_write_cnt;                 /* 0: writes ok, >0: deny writes. */
    struct inode_disk data;             /* Inode content. */
  };

/* Returns the block device sector that contains byte offset POS
   within INODE.
   Returns -1 if INODE does not contain data for a byte at offset
   POS. */
static block_sector_t
byte_to_sector (const struct inode *inode, off_t pos) 
{
  ASSERT (inode != NULL);
  if (pos < inode->data.length)
    /* pos가 몇 번째 데이터 블록인지(pos/512) 구해서 index 구조를 따라간다.
       읽기용이라 alloc=false: 아직 할당 안 된 블록(hole)이면 0을 돌려준다.
       inode가 const라서 index_to_sector에 넘기려고 캐스팅한다(alloc=false라 수정은 없음). */
    return index_to_sector ((struct inode_disk *) &inode->data,
                            pos / BLOCK_SECTOR_SIZE, false);
  else
    return -1;
}

/* List of open inodes, so that opening a single inode twice
   returns the same `struct inode'. */
static struct list open_inodes;

/* Initializes the inode module. */
void
inode_init (void) 
{
  list_init (&open_inodes);
}

/* Initializes an inode with LENGTH bytes of data and
   writes the new inode to sector SECTOR on the file system
   device.
   Returns true if successful.
   Returns false if memory or disk allocation fails. */
bool
inode_create (block_sector_t sector, off_t length, bool is_dir)
{
  struct inode_disk *disk_inode = NULL;
  bool success = false;

  ASSERT (length >= 0);
  ASSERT (sizeof *disk_inode == BLOCK_SECTOR_SIZE);

  /* calloc이라 direct/indirect/doubly_indirect가 전부 0(=미할당)으로 시작한다. */
  disk_inode = calloc (1, sizeof *disk_inode);
  if (disk_inode != NULL)
    {
      size_t sectors = bytes_to_sectors (length);
      size_t i;

      disk_inode->length = length;
      disk_inode->magic = INODE_MAGIC;
      disk_inode->is_dir = is_dir; // file / dir 구분. 
      success = true;

      /* 기존: free_map_allocate(sectors, &start)로 "연속된" 섹터를 한 번에 잡음
         → 빈 공간이 흩어져 있으면 실패(external fragmentation).
         변경: 블록을 하나씩 따로 할당해 index 구조에 기록 → 연속일 필요 없음. */
      for (i = 0; i < sectors; i++)
        if (index_to_sector (disk_inode, i, true) == 0)   /* 할당 + 0으로 채움 */
          {
            success = false;     /* 디스크 꽉 참 */
            break;
          }

      if (success)
        block_write (fs_device, sector, disk_inode);   /* inode를 디스크에 기록 */
      else
        free_all (disk_inode);   /* 중간에 실패하면 지금까지 잡은 블록 반납 */
      free (disk_inode);
    }
  return success;
}

/* Reads an inode from SECTOR
   and returns a `struct inode' that contains it.
   Returns a null pointer if memory allocation fails. */
struct inode *
inode_open (block_sector_t sector)
{
  struct list_elem *e;
  struct inode *inode;

  /* Check whether this inode is already open. */
  for (e = list_begin (&open_inodes); e != list_end (&open_inodes);
       e = list_next (e)) 
    {
      inode = list_entry (e, struct inode, elem);
      if (inode->sector == sector) 
        {
          inode_reopen (inode);
          return inode; 
        }
    }

  /* Allocate memory. */
  inode = malloc (sizeof *inode);
  if (inode == NULL)
    return NULL;

  /* Initialize. */
  list_push_front (&open_inodes, &inode->elem);
  inode->sector = sector;
  inode->open_cnt = 1;
  inode->deny_write_cnt = 0;
  inode->removed = false;
  block_read (fs_device, inode->sector, &inode->data);
  return inode;
}

/* Reopens and returns INODE. */
struct inode *
inode_reopen (struct inode *inode)
{
  if (inode != NULL)
    inode->open_cnt++;
  return inode;
}

/* Returns INODE's inode number. */
block_sector_t
inode_get_inumber (const struct inode *inode)
{
  return inode->sector;
}

/* Closes INODE and writes it to disk.
   If this was the last reference to INODE, frees its memory.
   If INODE was also a removed inode, frees its blocks. */
void
inode_close (struct inode *inode) 
{
  /* Ignore null pointer. */
  if (inode == NULL)
    return;

  /* Release resources if this was the last opener. */
  if (--inode->open_cnt == 0)
    {
      /* Remove from inode list and release lock. */
      list_remove (&inode->elem);
 
      /* Deallocate blocks if removed. */
      if (inode->removed) 
        {
          /* 데이터 블록이 흩어져 있으니 index 구조를 따라가며 하나씩 해제
             (direct → indirect 블록 → doubly_indirect 블록까지). */
          free_all (&inode->data);
          free_map_release (inode->sector, 1);   /* inode 섹터 자체 */
        }

      free (inode); 
    }
}

/* Marks INODE to be deleted when it is closed by the last caller who
   has it open. */
void
inode_remove (struct inode *inode) 
{
  ASSERT (inode != NULL);
  inode->removed = true;
}

/* Reads SIZE bytes from INODE into BUFFER, starting at position OFFSET.
   Returns the number of bytes actually read, which may be less
   than SIZE if an error occurs or end of file is reached. */
off_t
inode_read_at (struct inode *inode, void *buffer_, off_t size, off_t offset) 
{
  uint8_t *buffer = buffer_;
  off_t bytes_read = 0;
  uint8_t *bounce = NULL;

  while (size > 0) 
    {
      /* Disk sector to read, starting byte offset within sector. */
      block_sector_t sector_idx = byte_to_sector (inode, offset);
      int sector_ofs = offset % BLOCK_SECTOR_SIZE;

      /* Bytes left in inode, bytes left in sector, lesser of the two. */
      off_t inode_left = inode_length (inode) - offset;
      int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
      int min_left = inode_left < sector_left ? inode_left : sector_left;

      /* Number of bytes to actually copy out of this sector. */
      int chunk_size = size < min_left ? size : min_left;
      if (chunk_size <= 0)
        break;

      /* grow-sparse: 파일 끝보다 훨씬 뒤에 쓰면 중간 블록은 할당되지 않는다(sector 0).
         그 부분은 디스크를 읽지 않고 0으로 채워준다. */
      if (sector_idx == 0)
        memset (buffer + bytes_read, 0, chunk_size);
      else if (sector_ofs == 0 && chunk_size == BLOCK_SECTOR_SIZE)
        {
          /* Read full sector directly into caller's buffer. */
          block_read (fs_device, sector_idx, buffer + bytes_read);
        }
      else 
        {
          /* Read sector into bounce buffer, then partially copy
             into caller's buffer. */
          if (bounce == NULL) 
            {
              bounce = malloc (BLOCK_SECTOR_SIZE);
              if (bounce == NULL)
                break;
            }
          block_read (fs_device, sector_idx, bounce);
          memcpy (buffer + bytes_read, bounce + sector_ofs, chunk_size);
        }
      
      /* Advance. */
      size -= chunk_size;
      offset += chunk_size;
      bytes_read += chunk_size;
    }
  free (bounce);

  return bytes_read;
}

/* Writes SIZE bytes from BUFFER into INODE, starting at OFFSET.
   Returns the number of bytes actually written, which may be
   less than SIZE if end of file is reached or an error occurs.
   (Normally a write at end of file would extend the inode, but
   growth is not yet implemented.) */
off_t
inode_write_at (struct inode *inode, const void *buffer_, off_t size,
                off_t offset) 
{
  const uint8_t *buffer = buffer_;
  off_t bytes_written = 0;
  uint8_t *bounce = NULL;

  if (inode->deny_write_cnt)
    return 0;

  /* file growth: 파일 끝을 넘어서 쓰면 길이를 먼저 늘린다.
     그래야 아래 루프의 inode_left(= length - offset)가 양수가 되어 끝까지 쓴다.
     (기존 코드는 inode_left가 0이라 EOF에서 바로 break했음) */
  if (offset + size > inode->data.length)
    {
      inode->data.length = offset + size;
      block_write (fs_device, inode->sector, &inode->data);
    }

  while (size > 0) 
    {
      /* Sector to write, starting byte offset within sector. */
      /* 쓰기용이라 alloc=true: 이 위치의 블록이 없으면 지금 할당한다.
         (indirect / doubly_indirect 블록이 없으면 그것도 같이 할당됨) */
      block_sector_t sector_idx = index_to_sector (&inode->data,
                                                   offset / BLOCK_SECTOR_SIZE,
                                                   true);
      int sector_ofs = offset % BLOCK_SECTOR_SIZE;

      /* Bytes left in inode, bytes left in sector, lesser of the two. */
      off_t inode_left = inode_length (inode) - offset;
      int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
      int min_left = inode_left < sector_left ? inode_left : sector_left;

      /* Number of bytes to actually write into this sector. */
      int chunk_size = size < min_left ? size : min_left;
      if (chunk_size <= 0 || sector_idx == 0)   /* 0 = 디스크가 꽉 차서 할당 실패 */
        break;

      if (sector_ofs == 0 && chunk_size == BLOCK_SECTOR_SIZE)
        {
          /* Write full sector directly to disk. */
          block_write (fs_device, sector_idx, buffer + bytes_written);
        }
      else 
        {
          /* We need a bounce buffer. */
          if (bounce == NULL) 
            {
              bounce = malloc (BLOCK_SECTOR_SIZE);
              if (bounce == NULL)
                break;
            }

          /* If the sector contains data before or after the chunk
             we're writing, then we need to read in the sector
             first.  Otherwise we start with a sector of all zeros. */
          if (sector_ofs > 0 || chunk_size < sector_left) 
            block_read (fs_device, sector_idx, bounce);
          else
            memset (bounce, 0, BLOCK_SECTOR_SIZE);
          memcpy (bounce + sector_ofs, buffer + bytes_written, chunk_size);
          block_write (fs_device, sector_idx, bounce);
        }

      /* Advance. */
      size -= chunk_size;
      offset += chunk_size;
      bytes_written += chunk_size;
    }
  free (bounce);

  /* index_to_sector가 direct[]/indirect/doubly_indirect를 바꿨을 수 있으므로
     메모리의 inode_disk를 디스크에 다시 써야 재부팅 후에도 남는다(persistence). */
  block_write (fs_device, inode->sector, &inode->data);

  return bytes_written;
}

/* Disables writes to INODE.
   May be called at most once per inode opener. */
void
inode_deny_write (struct inode *inode) 
{
  inode->deny_write_cnt++;
  ASSERT (inode->deny_write_cnt <= inode->open_cnt);
}

/* Re-enables writes to INODE.
   Must be called once by each inode opener who has called
   inode_deny_write() on the inode, before closing the inode. */
void
inode_allow_write (struct inode *inode) 
{
  ASSERT (inode->deny_write_cnt > 0);
  ASSERT (inode->deny_write_cnt <= inode->open_cnt);
  inode->deny_write_cnt--;
}

/* Returns the length, in bytes, of INODE's data. */
off_t
inode_length (const struct inode *inode)
{
  return inode->data.length;
}

bool
inode_is_dir(const struct inode *inode)
{
  return inode->data.is_dir; // inode_disk의 is_dir를 메모리 사본에서 읽음. 
}

int 
inode_open_cnt(const struct inode *inode)
{
  return inode->open_cnt; // 이 inode를 몇 개 열고 있는지. 
}
