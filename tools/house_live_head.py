"""A local display and USB-HID input shell for the already-running house.

All movement, interaction, camera and recording work remains in the canvas.
"""
from __future__ import annotations

import struct


def show_head(transport):
    import pygame

    pygame.init()
    window = pygame.display.set_mode((960, 540), pygame.RESIZABLE)
    pygame.display.set_caption("Marble Studio — shared house")
    clock = pygame.time.Clock()
    held = set()
    captured = False
    last_sequence = -1
    image = None
    shown_size = None
    running = True
    try:
        while running:
            dx = dy = 0
            for event in pygame.event.get():
                if event.type == pygame.QUIT:
                    running = False
                elif event.type == pygame.MOUSEBUTTONDOWN and not captured:
                    captured = True
                    pygame.event.set_grab(True)
                    pygame.mouse.set_visible(False)
                    pygame.mouse.get_rel()
                elif event.type == pygame.KEYDOWN:
                    if event.key == pygame.K_ESCAPE and captured:
                        captured = False
                        held.clear()
                        pygame.event.set_grab(False)
                        pygame.mouse.set_visible(True)
                    elif captured and 0 <= event.scancode < 512:
                        held.add(event.scancode)
                elif event.type == pygame.KEYUP:
                    held.discard(event.scancode)
                elif event.type == pygame.MOUSEMOTION and captured:
                    dx += event.rel[0]
                    dy += event.rel[1]
                elif event.type == pygame.WINDOWFOCUSLOST:
                    captured = False
                    held.clear()
                    pygame.event.set_grab(False)
                    pygame.mouse.set_visible(True)
            keys = [0] * 8
            for scancode in held:
                keys[scancode >> 6] |= 1 << (scancode & 63)
            with transport.lock:
                previous = transport.head_input
                if previous:
                    old_dx, old_dy = struct.unpack_from("<2d", previous, 64)
                    dx += old_dx
                    dy += old_dy
                transport.head_input = struct.pack("<8Q19d", *keys, dx, dy, float(captured), *([0.] * 16))
                # Keep the render size under control, independent of the OS window.
                transport.head_display = struct.pack("<IIIId", 640, 360, int(pygame.key.get_focused()), 1, 60.)
                frame = transport.display if transport.display_sequence != last_sequence else None
                last_sequence = transport.display_sequence
            if frame:
                width, height, pixels = frame
                image = pygame.image.frombytes(pixels, (width, height), "RGBA")
            size = window.get_size()
            if image and (frame or size != shown_size):
                window.blit(pygame.transform.smoothscale(image, size), (0, 0))
                pygame.display.flip()
                shown_size = size
            clock.tick(60)
    finally:
        pygame.quit()
