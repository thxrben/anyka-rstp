# libplat_mem.so — DMA Memory Pool

VI/VENC buffers must come from this pool, not `malloc()`, since
`ak_venc_encode_frame` resolves its Y-plane input pointer to a physical
address via `ak_mem_dma_vaddr2paddr` internally (see `libmpi_venc.md`).
This project doesn't call `ak_mem_dma_alloc_` directly (the VI layer
allocates its own buffers internally and hands back a usable pointer via
`AnykaViFrame.token`, see `libplat_vi.md`), but two functions from this
library are load-bearing anyway.

## `ak_mem_init(trace_flag, dma_trace_flag)` — REQUIRED, and easy to miss

```c
int ak_mem_init(unsigned int trace_flag, unsigned int dma_trace_flag); // pass 0,0
```

**Must be called before any DMA allocation happens** — including ones
triggered internally by other libraries (e.g. `ak_vi_set_dev_attr`'s
`isp_3D_NR_create` path in `libplat_vi.so`). This is the *only* place
`mem_dma_list`'s circular self-pointers get initialized
(`mem_dma_list.next = mem_dma_list.prev = &mem_dma_list`). Skip it and
the list stays zeroed, so the first real DMA allocation walks a null
pointer while trying to splice itself into the list — a hard segfault.

This isn't automatic: this library's own constructor only does standard
EH-frame registration, nothing DMA-related. The real `anyka_ipc` must call
this itself very early in its own startup — nothing else does it for you.
**This exact gap crashed this project twice** before being found (see
[[rtsp-poc-vi-dev-attr-crash-fix]] round 3) — call it as the very first
thing in your own init, before `ak_vi_open` even.

## `ak_mem_dma_vaddr2paddr(vaddr, &paddr_out)` — has a silent-failure mode, know this before using it

```c
int ak_mem_dma_vaddr2paddr(void *vaddr, unsigned int *paddr_out);
```

Walks a circular linked list of tracked DMA allocations doing an **exact
equality match** against each entry's *base* address. If `vaddr` is a
tracked allocation's base address, translation succeeds normally. **If
`vaddr` is anything else — e.g. a valid pointer partway into an
allocation, not the base — the function returns 0 (success!) without ever
writing through `paddr_out`.** There's no error path for "not found" in
the common case; it just silently no-ops, leaving the caller's output
variable at whatever it was before (commonly `0`/uninitialized).

**Concretely**: translating `y_vaddr + width*height` (a mid-buffer UV
offset) rather than `y_vaddr` itself "succeeds" while producing a useless
zero output — this exact trap cost a full debugging round before being
understood (see [[rtsp-poc-vi-dev-attr-crash-fix]] round 9). If you need
to translate an address that isn't itself a tracked allocation base,
translate the *base* first, then apply your own offset arithmetic to the
resulting **physical** address afterward.

In this project's actual usage, this function is called internally by
`ak_venc_encode_frame` for the Y plane — callers never need to invoke it
directly (see `libmpi_venc.md`'s note that the UV plane pointer must stay
virtual, specifically *because* nothing translates it for you and a raw
physical address isn't dereferenceable from userspace).

## Other exports (declared, not exercised in detail by this project)

```c
void *ak_mem_dma_alloc_(int pool, unsigned int size, const char *tag, unsigned int ts);
void ak_mem_dma_free(void *ptr);
```

## Related

- [[rtsp-poc-vi-dev-attr-crash-fix]] — rounds 3 (`ak_mem_init`) and 8–10 (the vaddr2paddr silent-miss trap, disentangled from an unrelated struct-layout bug in the same debugging arc).
- `libplat_vi.md`, `libmpi_venc.md` — the two libraries whose internals actually call into this one.
