# SPDX-License-Identifier: GPL-3.0-only
"""Check Vulkan queue result accounting without a driver. Pass a booted simulator UDID."""
from pathlib import Path
import subprocess
import sys
import tempfile

source = Path('wine/Vulkan.m').read_text()
body = source[source.index('static VkResult present('):source.index('#define PER_DRIVER')]
test = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdbool.h>
#include <assert.h>
#define VK_EXT_present_timing 1
typedef void *VkQueue;
typedef enum { VK_SUCCESS, VK_SUBOPTIMAL_KHR, VK_ERROR_DEVICE_LOST,
               VK_ERROR_OUT_OF_DATE_KHR, VK_ERROR_SURFACE_LOST_KHR,
               VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT, VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT, VK_ERROR_OUT_OF_HOST_MEMORY } VkResult;
typedef struct { uint32_t swapchainCount; VkResult *pResults; } VkPresentInfoKHR;
static int pictures, shown, calls, failures;
static void gamescope_shown(void) { ++shown; }
static VkResult result;
static VkResult submit(VkQueue q, const VkPresentInfoKHR *info) {
    assert(q == &result && info);
    ++calls;
    return result;
}
static VkResult (*present_of[])(VkQueue, const VkPresentInfoKHR *) = {submit, submit};
""" + body + r"""
static void check(VkResult r, int count, VkResult *results, int expected) {
    VkPresentInfoKHR info = { count, results };
    int n = pictures, t = shown, c = calls;
    result = r;
    assert(present(c % 2, &result, &info) == r && calls == c + 1);
    failures += pictures - n != expected || shown - t != expected;
}
int main(void) {
    VkResult both[] = { VK_ERROR_OUT_OF_DATE_KHR, VK_ERROR_OUT_OF_DATE_KHR };
    check(VK_ERROR_OUT_OF_DATE_KHR, 1, NULL, 0);
    check(VK_ERROR_SURFACE_LOST_KHR, 1, NULL, 0);
    check(VK_ERROR_DEVICE_LOST, 1, NULL, 0);
    check(VK_SUCCESS, 1, NULL, 1);
    check(VK_SUBOPTIMAL_KHR, 1, NULL, 1);
    check(VK_ERROR_OUT_OF_DATE_KHR, 2, both, 0);
    both[1] = VK_SUCCESS;
    check(VK_ERROR_OUT_OF_DATE_KHR, 2, both, 1);
    check(VK_ERROR_OUT_OF_HOST_MEMORY, 2, both, 0);
    check(VK_ERROR_DEVICE_LOST, 2, both, 0);
    check(VK_ERROR_OUT_OF_DATE_KHR, 2, NULL, 0);
    both[1] = VK_SUBOPTIMAL_KHR;
    check(VK_ERROR_SURFACE_LOST_KHR, 2, both, 1);
    check(VK_ERROR_PRESENT_TIMING_QUEUE_FULL_EXT, 2, both, 1);
    both[0] = both[1] = VK_SUCCESS;
    check(VK_SUCCESS, 2, both, 1);
    printf("%d requests, %d accounting errors\n", calls, failures);
    return failures != 0;
}
"""
with tempfile.TemporaryDirectory() as directory:
    path = Path(directory) / 'present'
    subprocess.run(['xcrun', '--sdk', 'iphonesimulator', 'clang', '-target',
                    'arm64-apple-ios17.0-simulator', '-Wall', '-Werror', '-x', 'c', '-',
                    '-o', str(path)], input=test, text=True, check=True)
    sys.exit(subprocess.run(['xcrun', 'simctl', 'spawn', sys.argv[1], str(path)]).returncode)
