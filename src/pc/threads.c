#ifdef __APPLE__
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif

#include "common.h"

#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#ifdef _WIN32
void* mmx4_pc_fiber_scheduler(void);
void* mmx4_pc_fiber_create(size_t stack_size, void (*entry)(void*), void* parameter);
void mmx4_pc_fiber_delete(void* fiber);
void mmx4_pc_fiber_switch(void* fiber);
#elif defined(__3DS__)
void mmx4_3ds_fiber_switch(void** from_sp, void* to_sp);
void mmx4_3ds_fiber_trampoline(void);
#else
#include <ucontext.h>
#endif

#ifdef MMX4_PC_ASAN
#include <sanitizer/common_interface_defs.h>
#endif

#define PC_THREAD_COUNT 4
#ifdef __3DS__
#define PC_THREAD_STACK_SIZE (64 * 1024)
#else
#define PC_THREAD_STACK_SIZE (256 * 1024)
#endif

struct PcThread {
#ifdef _WIN32
    void* fiber;
#elif defined(__3DS__)
    void* sp;
#else
    ucontext_t context;
#endif
    void (*entry)(void);
    unsigned char* stack;
    int initialized;
    int restart;
#ifdef MMX4_PC_ASAN
    void* asan_fake_stack;
#endif
};

static struct GameThread game_threads[PC_THREAD_COUNT];
static struct PcThread pc_threads[PC_THREAD_COUNT];
#ifdef _WIN32
static void* scheduler_fiber;
#elif defined(__3DS__)
static void* scheduler_sp;
#else
static ucontext_t scheduler_context;
#endif
static int current_thread = -1;
static int debug_threads = -1;
#ifdef MMX4_PC_ASAN
static void* scheduler_asan_fake_stack;
static const void* scheduler_stack_bottom;
static size_t scheduler_stack_size;
#endif

static int thread_debug_enabled(void)
{
    if (debug_threads < 0)
        debug_threads = getenv("MMX4_THREAD_DEBUG") != NULL;
    return debug_threads;
}

struct GameThread* D_801F8300;

#if !defined(_WIN32) && !defined(__3DS__)
static void thread_trampoline(int slot)
{
#ifdef MMX4_PC_ASAN
    __sanitizer_finish_switch_fiber(
        NULL, &scheduler_stack_bottom, &scheduler_stack_size);
#endif
    pc_threads[slot].entry();
    game_threads[slot].state = 0;
    pc_threads[slot].initialized = 0;
    current_thread = -1;
#ifdef MMX4_PC_ASAN
    __sanitizer_start_switch_fiber(
        NULL, scheduler_stack_bottom, scheduler_stack_size);
#endif
}
#endif

#ifdef _WIN32
static void fiber_main(void* parameter)
{
    int slot = (int)(intptr_t)parameter;
    pc_threads[slot].entry();
    game_threads[slot].state = 0;
    pc_threads[slot].initialized = 0;
    current_thread = -1;
    mmx4_pc_fiber_switch(scheduler_fiber);
    abort();
}

static void prepare_thread(int slot)
{
    struct PcThread* thread = &pc_threads[slot];
    if (thread->fiber != NULL)
        mmx4_pc_fiber_delete(thread->fiber);
    thread->fiber = mmx4_pc_fiber_create(PC_THREAD_STACK_SIZE, fiber_main, (void*)(intptr_t)slot);
    if (thread->fiber == NULL)
        abort();
    thread->initialized = 1;
    thread->restart = 0;
}

static void switch_to_thread(struct PcThread* thread)
{
    scheduler_fiber = mmx4_pc_fiber_scheduler();
    mmx4_pc_fiber_switch(thread->fiber);
}

static void switch_to_scheduler(struct PcThread* thread)
{
    (void)thread;
    mmx4_pc_fiber_switch(scheduler_fiber);
}
#elif defined(__3DS__)
void mmx4_3ds_fiber_entry(int slot)
{
    pc_threads[slot].entry();
    game_threads[slot].state = 0;
    pc_threads[slot].initialized = 0;
    current_thread = -1;
    mmx4_3ds_fiber_switch(&pc_threads[slot].sp, scheduler_sp);
    abort();
}

static void switch_to_thread(struct PcThread* thread)
{
    mmx4_3ds_fiber_switch(&scheduler_sp, thread->sp);
}

static void switch_to_scheduler(struct PcThread* thread)
{
    mmx4_3ds_fiber_switch(&thread->sp, scheduler_sp);
}

static void prepare_thread(int slot)
{
    struct PcThread* thread = &pc_threads[slot];
    uintptr_t top;
    uint32_t* frame;

    if (thread->stack == NULL) {
        thread->stack = malloc(PC_THREAD_STACK_SIZE);
        if (thread->stack == NULL)
            abort();
    }
    // 8-byte aligned stack top per ARM EABI, reserving 104 bytes (26 words):
    //   words [0..15] : d8-d15 (zeroed)
    //   word  [16]    : r3 (padding)
    //   word  [17]    : r4 = slot
    //   words [18..24]: r5-r11 (zeroed)
    //   word  [25]    : pc = mmx4_3ds_fiber_trampoline
    top = ((uintptr_t)(thread->stack + PC_THREAD_STACK_SIZE)) & ~(uintptr_t)7;
    top -= 26 * sizeof(uint32_t);
    frame = (uint32_t*)top;
    for (int i = 0; i < 26; i++)
        frame[i] = 0;
    frame[17] = (uint32_t)slot;
    frame[25] = (uint32_t)(uintptr_t)mmx4_3ds_fiber_trampoline;
    thread->sp = (void*)frame;
    thread->initialized = 1;
    thread->restart = 0;
}
#else
static void switch_to_thread(struct PcThread* thread)
{
    swapcontext(&scheduler_context, &thread->context);
}

static void switch_to_scheduler(struct PcThread* thread) { swapcontext(&thread->context, &scheduler_context); }

static void prepare_thread(int slot)
{
    struct PcThread* thread = &pc_threads[slot];
    if (thread->stack == NULL) {
        thread->stack = malloc(PC_THREAD_STACK_SIZE);
        if (thread->stack == NULL)
            abort();
    }
    getcontext(&thread->context);
    thread->context.uc_stack.ss_sp = thread->stack;
    thread->context.uc_stack.ss_size = PC_THREAD_STACK_SIZE;
    thread->context.uc_link = &scheduler_context;
    makecontext(&thread->context, (void (*)(void))thread_trampoline, 1, slot);
    thread->initialized = 1;
    thread->restart = 0;
}
#endif

void mmx4_pc_threads_init(void)
{
    s32 slot;
    for (slot = 0; slot < PC_THREAD_COUNT; slot++) {
        game_threads[slot].state = 0;
        pc_threads[slot].entry = NULL;
        pc_threads[slot].initialized = 0;
        pc_threads[slot].restart = 0;
#ifdef MMX4_PC_ASAN
        pc_threads[slot].asan_fake_stack = NULL;
#endif
    }
    D_801F8300 = &game_threads[0];
}

struct GameThread* mmx4_pc_thread_slot(s32 slot)
{
    return &game_threads[slot];
}

void mmx4_pc_thread_create(s32 slot, void (*entry)(void))
{
    if (thread_debug_enabled())
        fprintf(stderr, "MMX4 PC: thread %d create entry=%p\n", slot,
            (void*)entry);
    pc_threads[slot].entry = entry;
    game_threads[slot].state = 2;
    prepare_thread(slot);
}

void mmx4_pc_thread_run(s32 slot)
{
    struct PcThread* thread = &pc_threads[slot];
    if (thread->entry == NULL || game_threads[slot].state == 0)
        return;
    if (!thread->initialized || thread->restart)
        prepare_thread(slot);
    if (thread_debug_enabled())
        fprintf(stderr, "MMX4 PC: thread %d run state=%u entry=%p\n", slot,
            game_threads[slot].state, (void*)thread->entry);
    current_thread = slot;
    D_801F8300 = &game_threads[slot];
#ifdef MMX4_PC_ASAN
    __sanitizer_start_switch_fiber(
        &scheduler_asan_fake_stack, thread->stack, PC_THREAD_STACK_SIZE);
#endif
    switch_to_thread(thread);
#ifdef MMX4_PC_ASAN
    __sanitizer_finish_switch_fiber(
        scheduler_asan_fake_stack, NULL, NULL);
#endif
    current_thread = -1;
}

void mmx4_pc_thread_yield(void)
{
    int slot = current_thread;
    if (slot < 0)
        abort();
    if (thread_debug_enabled())
        fprintf(stderr, "MMX4 PC: thread %d yield state=%u timer=%d\n", slot,
            game_threads[slot].state, game_threads[slot].timer);
#ifdef MMX4_PC_ASAN
    __sanitizer_start_switch_fiber(
        &pc_threads[slot].asan_fake_stack,
        scheduler_stack_bottom, scheduler_stack_size);
#endif
    switch_to_scheduler(&pc_threads[slot]);
#ifdef MMX4_PC_ASAN
    __sanitizer_finish_switch_fiber(
        pc_threads[slot].asan_fake_stack, NULL, NULL);
#endif
}

void mmx4_pc_thread_close(void)
{
    int slot = current_thread;
    if (slot < 0)
        abort();
    pc_threads[slot].initialized = 0;
#ifdef MMX4_PC_ASAN
    __sanitizer_start_switch_fiber(
        NULL, scheduler_stack_bottom, scheduler_stack_size);
#endif
    switch_to_scheduler(&pc_threads[slot]);
    abort();
}
void mmx4_pc_thread_replace(void (*entry)(void))
{
    int slot = current_thread;
    if (slot < 0)
        abort();
    if (thread_debug_enabled())
        fprintf(stderr, "MMX4 PC: thread %d replace entry=%p\n", slot,
            (void*)entry);
    pc_threads[slot].entry = entry;
    pc_threads[slot].restart = 1;
    game_threads[slot].state = 2;
#ifdef MMX4_PC_ASAN
    __sanitizer_start_switch_fiber(
        NULL, scheduler_stack_bottom, scheduler_stack_size);
#endif
    switch_to_scheduler(&pc_threads[slot]);
    abort();
}
