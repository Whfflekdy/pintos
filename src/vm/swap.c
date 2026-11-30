// swap table
#include "vm/swap.h"
#include <bitmap.h>
#include <debug.h>
#include <stdint.h>
#include "devices/block.h"
#include "threads/synch.h"
#include "threads/vaddr.h"

#define SECTORS_PER_SLOT (PGSIZE/BLOCK_SECTOR_SIZE)

static struct block *swap_block;

static struct bitmap *swap_map;

static struct lock swap_lock;

void 
swap_init(void)
{
    lock_init(&swap_lock);

    swap_block=block_get_role(BLOCK_SWAP);

    size_t slot_cnt = 0;
    if(swap_block != NULL)
        slot_cnt = block_size(swap_block) / SECTORS_PER_SLOT;
    // slot의 개수 = sector 수 / 8; 

    swap_map = bitmap_create(slot_cnt);
    if(swap_map == NULL)
        PANIC("swap_init: cannot create swap bitmap");
}

size_t
swap_out(void *kpage)
{
    // 락 잡고 빈 슬롯 찾기
    lock_acquire(&swap_lock);
    size_t slot = bitmap_scan_and_flip(swap_map, 0, 1, false);
    lock_release(&swap_lock);

    // swap에 빈 슬롯이 없으면 panic
    if(slot == BITMAP_ERROR)
        PANIC("swap_out: swap is full");

    // page를 sector 8개로 나눠 사용하기
    size_t i;
    for(i=0; i< SECTORS_PER_SLOT; i++)
        block_write(swap_block, slot *SECTORS_PER_SLOT +i,
                    (uint8_t *)kpage +i*BLOCK_SECTOR_SIZE);
    return slot;
}

// 슬롯의 한 페이지를 kpage로 읽어오고 슬롯을 비우는 작업(swap-in)
void 
swap_in (size_t slot, void *kpage)
{
    size_t i;
    for(i=0; i<SECTORS_PER_SLOT; i++)
        block_read(swap_block, slot * SECTORS_PER_SLOT +i,
                   (uint8_t *)kpage +i *BLOCK_SECTOR_SIZE);
    swap_free(slot);
}

// slot을 비움
void
swap_free(size_t slot)
{
    lock_acquire(&swap_lock);
    ASSERT(bitmap_test(swap_map, slot));
    bitmap_reset(swap_map, slot);
    lock_release(&swap_lock);
}