=========
Splashlog
=========

Splashlog is an ARM64 early framebuffer console with a persistent boot log.
Enable ``CONFIG_SPLASHLOG=y`` to build it into the kernel; the default is off.
It selects ``FONT_SUPPORT`` and ``FONT_8x16``. The SM7675 target enables the
option, but runtime activation still requires ``spl.enable=1``.

Diagnostic levels
=================

``spl.bootdump=0`` (default)
  Minimal console, compact status and a one-line kernel fault marker. Module
  tracking, module pathname allocation/resolution, evidence summaries, stack
  collection and periodic service sampling are disabled. This does not filter
  the original call trace emitted after a kernel Oops. Routine stack dumps
  before an Oops are suppressed.

``spl.bootdump=1``
  Adds selected evidence, module attempts/failures and bounded module/progress
  summaries. Names are copied before module initialization can release their
  storage. Duplicate loads are counted separately from actual failures.

``spl.bootdump=2``
  Adds kernel fault stacks, blocked/init task context and periodic service
  snapshots. Service sampling runs about every 15 seconds during the first
  600 seconds. These diagnostics can add scheduling and logging overhead.

Module-load lifecycle evidence
==============================

With ``spl.bootdump`` at 1 or 2, panic and splashlog fault summaries include
``LOAD_OPEN`` records for module loads that had not reached the syscall's
completion hook when the snapshot was taken. Each record has the loader PID,
module/file name, current phase, total elapsed time and time in that phase.
Level 2 also requests the task state and stack when the task is still available.
``overflow`` counts loads that could not be tracked because all tracking slots
were occupied.

The phases are ``file/load/wait`` (the ``init_module``/``finit_module`` call is
still preparing or loading the image), ``init`` (the module's init function is
running), ``init-returned`` (init returned and module registration/notification
continues), ``async-sync`` (the loader is waiting for global async work to
finish), and ``finish`` (module finalization is returning to the syscall).
Successful or failed return from the syscall clears the record.

An open record is evidence that the load call had not completed at snapshot
time, not proof that the module caused a hang. A panic can interrupt a healthy
load; ``async-sync`` waits for global async work and does not identify which
probe is outstanding. Correlate a long-lived record with its task state/stack,
preceding logs, and repeated observations before attributing the stall.

The former ``/data`` directory scanning has been removed. Splashlog does not
open or enumerate ``/data`` to collect diagnostics. Level 2 can inspect selected
tasks and their existing file descriptors; that is not a filesystem scan.
Block-device enumeration and heartbeat output require their own options.

Reserved memory and display ownership
=====================================

The bootloader framebuffer must be reserved RAM with a valid linear mapping.
The current target defaults are physical address ``0xe3940000``, a
``0x2b00000``-byte reservation, 1240 by 2772 pixels and four bytes per pixel.
These values describe this target, not a portable framebuffer discovery ABI.
Verify the actual bootloader geometry and every frame used for scanout before
enabling writes on another device.

Previous-boot replay reads the existing ``console-ramoops-0`` record. Splashlog
does not reserve or write a separate persistent black-box region. The ramoops
layout and ownership remain the device tree's responsibility.

The native display driver must call ``splashlog_display_takeover()`` when it
owns scanout. Normal framebuffer writes and redraw timers then stop.
``splashlog_buffer_in_use()`` lets the display integration retain memory still
owned by splashlog. Do not treat takeover as a framebuffer-memory release API.

Boot parameters and compatibility
=================================

The following spellings are registered by ``drivers/misc/splashlog.c``.
``spl.`` and ``splashlog.`` are not interchangeable prefixes.

``spl.enable[=1]``
  Activate splashlog. ``=0`` leaves it disabled on a normal single occurrence.
``spl.bootdump=0|1|2``
  Select the cumulative diagnostic level above. Invalid values select 0.
  ``splashlog.bootdump`` is not a registered alias.
``spl.fb=0|1|2|3``
  0 disables framebuffer writes, 1 uses the available frame buffers (default),
  2 uses one frame with continuous updates, and 3 freezes one frame after
  console replay.
``splashlog.phys=<address>``
  Set the framebuffer physical base. This does not reserve memory.
``splashlog.width=<pixels>`` / ``splashlog.height=<pixels>``
  Override width (320--4096) and height (320--8192).
``splashlog.scale=1|1.5|2|3``
  Set live glyph scale; the default is 1.5 (12 by 24 pixels). Replay keeps
  its fixed 8 by 16 pixel glyphs.
``splashlog.drop=<patterns>`` / ``spl.drop=<patterns>``
  Aliases for the same console drop-pattern filter. Filtering can hide useful
  evidence; it does not restore messages lost before console delivery.
``splashlog.quiet``
  Disable the normal animation timer; it does not silence the kernel console.
``splashlog.mods``
  Request per-module display messages when module diagnostics are enabled.
``spl.beat``
  Explicitly enable heartbeat output and persistent heartbeat samples.
``spl.blk=1|y|Y``
  Explicitly request block-device enumeration during fault handling.
``spl.reboot_log=1``
  Preserve orderly-reboot details in the kernel log, including the reboot task.
  On a reboot to recovery, also retain the latest Android init power
  request line if it is still present in the kernel log.
``spl.reboot_trace=1``
  Include the reboot task's kernel stack when reboot logging is enabled.

Fault-policy options
====================

These options deliberately change failure or restart behavior. They are
disabled by default and are independent of the diagnostic level. Raising
``spl.bootdump`` does not enable a deadline, hang restart or panic-on-WARN.
Use them only for a diagnostic boot with an understood recovery path.

``spl.deadline=<seconds[.milliseconds]>``
  Arm a boot deadline that queues diagnostics and a warm restart. Zero leaves
  it disabled. The integer seconds are capped at 600; up to three fractional
  digits are accepted. This is a diagnostic timer, not a userspace health
  monitor, and can restart a boot that would otherwise complete.
``spl.deadline_panic[=1]``
  With a deadline, request a diagnostic panic instead of the ordinary deadline
  restart path. ``=0`` disables this policy.
``spl.hang=<seconds>``
  Arm the console-silence watchdog (accepted range 2--300). Silence can be
  normal; this option can restart a functioning system. Omit it to disable.
``splashlog.stall=<seconds>``
  Arm the boot-stall check (0--600; default 0). A qualifying stalled boot with
  blocked tasks deliberately panics.
``splashlog.wp=<milliseconds>``
  Arm ``panic_on_warn`` after the requested uptime; default 0 is disabled.
``splashlog.oops[=continue]``
  Clear ``panic_on_oops`` during splashlog initialization. Continuing after an
  oops can leave corrupted kernel state; this is a diagnostic override.
``spl.reboot_on_oops[=1]``
  Request the diagnostic restart path after an oops. ``=0`` disables it.
``spl.halt=0|1|2|3``
  Controls pstore replay without a separate replay parameter. 0 continues boot
  and shows current logs in the upper quarter with the prior pstore console
  below; 1 holds a prior panic replay full-screen, and 2 holds any available
  prior pstore console full-screen. 3 shows the demo view full-screen, lets
  userspace init load the volume-key input driver, then freezes userspace after
  the input device registers. It does not require a prior pstore record.
  Held views need manual restart. Volume-down short/long presses navigate held
  views and the menu when the input device has registered.
``spl.autopage=0|1``
  Enable automatic page rotation for held views. Disabled by default; set to 1
  as a fallback when the volume-key input device is unavailable.
``spl.halt_delay=0..60``
  Seconds to let userspace proceed after the volume-key input device registers
  and PID 1 has exec'd userspace init before freezing userspace. The default is
  0 seconds; a positive value deliberately delays the freeze after both
  conditions are met.

Integration and limits
======================

All direct kernel hooks use ``include/linux/splashlog.h``. With
``CONFIG_SPLASHLOG=n`` they become inline no-ops, and the module-diagnostics
predicate returns false. With diagnostic level 0, ``finit_module()`` follows
the normal loading path without allocating or resolving a diagnostic pathname.

Splashlog retains the kernel's normal ``/dev/kmsg`` rate limit. Userspace
bursts may therefore lose lines before splashlog sees them; raising the global
burst limit is not part of this console integration.

Static interface checks do not establish bootability, crash-path safety or
reserved-memory ownership. Verify the target memory map and perform separate
enabled/disabled build and cold-boot tests before shipping a new integration.
