//! Glue to the C kernel: the global allocator is the kernel pool and a panic
//! becomes a bugcheck.

use core::alloc::{GlobalAlloc, Layout};
use core::fmt::Write;

extern "C" {
    fn ExAllocatePool(size: usize) -> *mut u8;
    fn ExFreePool(p: *mut u8);
    fn KeRustPanic(msg: *const u8, len: usize) -> !;
}

struct KernelAlloc;

unsafe impl GlobalAlloc for KernelAlloc {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        if layout.align() <= 16 {
            return ExAllocatePool(layout.size());
        }
        // Over-aligned: allocate extra room and stash the raw pointer just below.
        let raw = ExAllocatePool(layout.size() + layout.align() + 8);
        if raw.is_null() {
            return raw;
        }
        let aligned = ((raw as usize + 8 + layout.align() - 1) & !(layout.align() - 1)) as *mut u8;
        *(aligned as *mut *mut u8).sub(1) = raw;
        aligned
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        if layout.align() <= 16 {
            ExFreePool(ptr);
        } else {
            ExFreePool(*(ptr as *mut *mut u8).sub(1));
        }
    }
}

#[global_allocator]
static ALLOCATOR: KernelAlloc = KernelAlloc;

struct PanicBuf {
    data: [u8; 192],
    len: usize,
}

impl Write for PanicBuf {
    fn write_str(&mut self, s: &str) -> core::fmt::Result {
        let room = self.data.len() - self.len;
        let n = s.len().min(room);
        self.data[self.len..self.len + n].copy_from_slice(&s.as_bytes()[..n]);
        self.len += n;
        Ok(())
    }
}

#[panic_handler]
fn panic(info: &core::panic::PanicInfo) -> ! {
    let mut buf = PanicBuf { data: [0; 192], len: 0 };
    let _ = write!(buf, "fat32rs: {}", info);
    unsafe { KeRustPanic(buf.data.as_ptr(), buf.len) }
}
