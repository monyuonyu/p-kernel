# Third-party notices

The original p-kernel code in this repository is licensed under the BSD 3-Clause License (see `LICENSE`).
The files listed below come from other projects and stay under their own licenses, not under the BSD 3-Clause License.

## μT-Kernel 3.0 (`kernel/mtkernel3/`)

- Source: μT-Kernel 3.0 by TRON Forum (https://github.com/tron-forum/mtkernel_3). p-kernel carries its own changes to some of these files; they stay under the same license as the file they change.
- License: **T-License 2.2**. A few files still carry the T-License 2.1 header of the upstream release; each file's own header is what applies.
- The license text is included as `kernel/mtkernel3/docs/TEF000-219-200401.pdf`.

## Files derived from micro T-Kernel 2.0

These files outside `kernel/mtkernel3/` were derived from the micro T-Kernel 2.0 Software Package
(Copyright (C) 2006-2014 by Ken Sakamura, released by T-Engine Forum) and stay under the **T-License 2.0**, as their headers say:

- `include/typedef.h`
- `include/lib/libc/stddef.h`
- `lib/libc/string/string.c`

## Gradle wrapper (`android/gradlew`, `android/gradlew.bat`, `android/gradle/wrapper/gradle-wrapper.jar`)

The Gradle wrapper scripts are from the Gradle project and are licensed under the Apache License 2.0, as their headers say. The wrapper jar comes from the same project under the same license.
