# CTaskThread::Run and the task-queue reference protocol

Binary: HOI4 1.17 x86_64, `LC_UUID D7EC9213-B425-327C-BE2A-2DCF08F369E4`.
`fileoff = vmaddr - 0x100000000` (unslid addresses below).

- Worker loop: `CTaskThread::Run(void*)` = `sub_102a16db0`
  (`__ZN11CTaskThread3RunEPv`).
- Queue object: `r14 = *(void**)arg`.
- Queue mutex: `[queue+0x48]` (`boost::mutex`), locked by `sub_102a14410`,
  unlocked by `sub_102a14430`.
- Ring: monotonic index space of 0x400.
  - `[queue+0x90]` block pointer array (512 slots per block, 8 bytes/slot).
  - `[queue+0xa8]` consumer index.
  - `[queue+0xb0]` count (producer index = consumer + count).
  - slot(index) = `block[index >> 9][index & 0x1ff]`.
- Task object: `[item+0x8]` reference count, `[item+0x10]` callable,
  `[item+0x48]` state (patched `xchg` -> `mov`), `[item+0x50]` cleanup state.

## Ownership protocol around `item+8`

Enqueue (`sub_102a15c00`, the batch submit path):

1. Lock `[queue+0x48]`.
2. For each task: `slot = item`, then `lock inc [item+8]`. The ring slot now
   owns exactly one reference.
3. `count++` (`[queue+0xb0]`), notify the condition variable, unlock.

The slot write and the `inc` are under the same mutex as pop.

Pop (`sub_102a16e10..sub_102a16e70`, all under the mutex):

1. `item = slot(consumer)`.
2. `lock inc [item+8]` (0x102a16e38) - the consumer acquires a reference.
3. Re-read the same slot into `rdi`.
4. `lock dec [rdi+8]` (0x102a16e63); if it reaches zero, call the virtual
   destructor. This releases the ring slot's reference.
5. Advance `consumer++`, `count--` as one 16-byte SSE add; wrap the block array
   at 0x400.

Net effect of steps 2 and 4: the reference count does not change; only
ownership moves from the ring slot to the consumer. The pair is a ref
transfer, not an acquire/release of a second lifetime.

After the task runs (mutex already released):

- `lock dec [item+8]` (0x102a16eee) drops the consumer reference; at zero the
  object is destroyed. This dec is the lifetime release and must stay.
- The exception unwinding path (0x102a16f54) also drops the reference and
  destroys at zero.

## Why the inc/dec pair can be removed

The two atomics are redundant because the ring slot's reference can be handed
to the consumer directly:

- The pair is under the queue mutex, and enqueue is under the same mutex, so
  the slot cannot change between the two reads: `rbx == rdi`. There is no ABA
  window inside the pop.
- With the pair removed, the reference count goes `1 -> (run) -> 0` instead of
  `1 -> 2 -> 1 -> (run) -> 0`. The object is destroyed at the same point, by the
  same final dec, on both the normal and the exception path.
- The slot is never cleared on pop. A later enqueue overwrites it and
  increments the *new* item; it never touches the old item. The queue's
  destructor/drain uses the index+count window, so a popped slot is already
  outside it in both schemes.
- Ordering is unchanged: producer writes happen-before the mutex unlock, the
  consumer's mutex lock acquires them, and the final `lock dec` remains a full
  barrier. The removed `lock` operations were inside the mutex and added no
  ordering the mutex did not already provide.

Applied patches (`src/sites.c`, `HOI4_SHIM_PATCH_WORKER`):

| site | vmaddr | window | patch |
|---|---|---|---|
| WORKER_INC | 0x102a16e33 | `48 85 db 74 38 f0 ff 43 08` | offset 5: `f0 ff 43 08` -> `90 90 90 90` |
| WORKER_DEC | 0x102a16e63 | `f0 ff 4f 08 75 07 48 8b 07 ff 50 08 90` | offset 0: `f0 ff 4f 08 75 07` -> `eb 0b 90 90 90 90` |

`WORKER_DEC` is applied before `WORKER_INC`. If only one were ever applied,
skipping the release leaks a reference, while removing the acquire first could
destroy the task before it runs.

The `jmp +0xb` in the DEC site skips the now-unreachable destroy path
(`mov (%rdi),%rax; call *8(%rax)`), because at pop time the transferred
reference is still alive.

## Batching pops - design note, not applied

Taking 2-4 tasks per mutex acquisition would need to:

- read `count` once and clamp the batch to `min(count, 4)`. `count` can only
  change under the mutex, so the snapshot is consistent while the batch is
  taken.
- copy up to four slot pointers and take their references, then update the
  consumer index and count by `n` in one SSE add. The 0x400 block-array wrap
  (free the old block, advance `[queue+0x90]`, subtract 0x200 from the index)
  must run for every crossed boundary, not just when `consumer == 0x400`.
- unlock before running anything: a task can block, and holding the queue
  mutex across it would deadlock producers and every other worker.
- keep the empty/shutdown path intact. With a batch the loop must re-check
  `count` after the unlock and still fall into `[arg+0x10]` shutdown handling
  and the condition wait at `sub_102a16f80` when the queue drains.
- accept a fairness change: a worker that grabs four tasks holds the mutex
  slightly longer but runs four tasks between acquisitions, so producers (who
  only need it briefly to push) and other workers contend with it 4x less
  often. That is a net fairness win here, but it must be measured, not assumed.

None of that is expressible as a verified in-place byte patch: the loop body
would need a trampoline/hook or a rewritten code cave, and the block-wrap,
shutdown and exception paths would have to be reimplemented. It is left as a
design note.

If it is pursued, the sample needed is a live capture of `count`, the consumer
index and `[queue+0x90]` at the pop under 100% worker load, plus a shutdown
while the queue is non-empty, to confirm the batch never reads past `count`
and never skips the final drain.

## What still needs a live 100%-load run

- The ref-transfer patch is verified statically and by the offline window
  tests, but only a live run under full worker load can prove there is no
  latent second owner of a slot reference (for example a shutdown path that
  releases a slot that was already popped).
- Run with `HOI4_SHIM_PATCH_WORKER=1 HOI4_SHIM_PATCH_STATS=1`, exercise a long
  game at speed 5, then quit. A leak would show as growing memory; a
  use-after-free would crash in `CTaskThread::Run`.
- Compare `WORKER_DEC/WORKER_INC=applied` in the run summary and keep
  `HOI4_SHIM_PATCH_WORKER=0` as the rollback knob.
