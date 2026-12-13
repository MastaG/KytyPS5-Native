#!/usr/bin/env bash
set -euo pipefail

fail=0
note() { printf '[%s] %s\n' "$1" "$2"; }
need() {
    if command -v "$1" >/dev/null 2>&1; then
        note OK "$1: $(command -v "$1")"
    else
        note FAIL "$1 is not installed or not on PATH"
        fail=1
    fi
}

need mako-launch
need vulkaninfo

if command -v mako-launch >/dev/null 2>&1; then
    if mako-launch -- /usr/bin/true; then
        note OK "mako-launch wrapper executes a non-Vulkan test command"
    else
        note FAIL "mako-launch could not execute /usr/bin/true"
        fail=1
    fi
fi

if command -v vulkaninfo >/dev/null 2>&1; then
    vkinfo="$(vulkaninfo 2>/dev/null || true)"
    if [ -z "$vkinfo" ]; then
        note FAIL "vulkaninfo returned no Vulkan data; check the active Vulkan ICD/driver"
        fail=1
    else
        for ext in VK_KHR_push_descriptor VK_KHR_external_memory_fd VK_KHR_external_semaphore_fd; do
            if grep -Fq "$ext" <<<"$vkinfo"; then
                note OK "$ext is advertised"
            else
                note FAIL "$ext is not advertised by the current Vulkan stack"
                fail=1
            fi
        done
        if grep -Eq 'VK_KHR_timeline_semaphore|Vulkan Instance Version: 1\.[2-9]|apiVersion[[:space:]]*=[[:space:]]*1\.[2-9]' <<<"$vkinfo"; then
            note OK "Vulkan timeline semaphore support appears available (Vulkan 1.2+ or KHR extension)"
        else
            note WARN "Could not confirm timeline semaphore support from vulkaninfo output"
        fi
    fi
fi

if [ "$fail" -ne 0 ]; then
    note FAIL "Preflight failed. Resolve the missing launcher/Vulkan requirements before enabling KYTY_MAKO_FG."
    exit 1
fi
note OK "Preflight passed. This does not prove that MAKO matches Kyty's swapchain; confirm the active profile and generated FPS in-game."
