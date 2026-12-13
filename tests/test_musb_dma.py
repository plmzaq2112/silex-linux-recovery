"""Exercise the actual kernel helper after channel teardown without hardware."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "kernel/linux/drivers/usb/musb/musb_gadget.c"
PREFIX = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#define DMA_ADDR_INVALID UINT64_MAX
#define DMA_TO_DEVICE 1
#define DMA_FROM_DEVICE 2
#define dev_vdbg(...) ((void)0)
enum { UN_MAPPED, MUSB_MAPPED, PRE_MAPPED };
struct musb_ep { void *dma; };
struct musb_request { struct { uint64_t dma; size_t length; } request; int map_state, tx; struct musb_ep *ep; };
struct musb { void *controller; };
static int unmaps, syncs, capable = 1, direction;
static size_t unmapped_length;
#define is_buffer_mapped(req) (capable && (req)->map_state != UN_MAPPED)
static void dma_unmap_single(void *device, uint64_t address, size_t length, int mode) {
    (void)device; (void)address; unmaps++; direction = mode; unmapped_length = length;
}
static void dma_sync_single_for_cpu(void *device, uint64_t address, size_t length, int mode) {
    (void)device; (void)address; (void)length; (void)mode; syncs++;
}
'''
MAIN = r'''
int main(void) {
    struct musb m = {0};
    struct musb_ep ep = {0}; /* nuke already released this channel. */
    struct musb_request r = {{0x1234, 262144}, MUSB_MAPPED, 1, &ep};
    unmap_dma_buffer(&r, &m);
    assert(unmaps == 1 && r.map_state == UN_MAPPED && r.request.dma == DMA_ADDR_INVALID);
    assert(unmapped_length == 262144 && direction == DMA_TO_DEVICE);
    unmap_dma_buffer(&r, &m);
    assert(unmaps == 1);
    r.request.dma = 0x5678; r.map_state = PRE_MAPPED;
    unmap_dma_buffer(&r, &m);
    assert(unmaps == 1 && syncs == 1 && r.map_state == UN_MAPPED && r.request.dma == 0x5678);
    r.map_state = MUSB_MAPPED; r.tx = 0;
    unmap_dma_buffer(&r, &m);
    assert(unmaps == 2 && direction == DMA_FROM_DEVICE);
    capable = 0; r.map_state = MUSB_MAPPED;
    unmap_dma_buffer(&r, &m);
    assert(unmaps == 2);
    return 0;
}
'''


@unittest.skipUnless(SOURCE.is_file() and shutil.which("gcc"), "Needs the linked Linux tree and host gcc")
class MusbDmaTests(unittest.TestCase):
    def test_request_mapping_survives_channel_release_and_is_unmapped_once(self):
        source = SOURCE.read_text()
        start = source.index("static inline void unmap_dma_buffer(")
        end = source.index("/*\n * Immediately complete", start)
        helper = source[start:end]
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary)
            (path / "test.c").write_text(PREFIX + helper + MAIN)
            subprocess.run(["gcc", "-Wall", "-Wextra", "-Werror", str(path / "test.c"), "-o", str(path / "test")], check=True, capture_output=True)
            subprocess.run([str(path / "test")], check=True, capture_output=True)
