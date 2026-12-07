# glad — licensing of the vendored files

Generated with glad 2.0.8 (https://github.com/Dav1dde/glad, generator web service
https://gen.glad.sh) using:

    --api='gl:core=4.6' --extensions='GL_ARB_debug_output,GL_KHR_debug' c --loader

| File | License |
|---|---|
| `src/gl.c`, `include/glad/gl.h` | Generated code: **WTFPL OR CC0-1.0** (glad generator output), derived from the Khronos OpenGL XML API Registry which is **Apache-2.0** (SPDX: `(WTFPL OR CC0-1.0) AND Apache-2.0`). |
| `include/KHR/khrplatform.h` | Khronos "Materials" license (MIT-style), Copyright (c) 2008-2018 The Khronos Group Inc. — full text at the top of the file. |

Apache License 2.0 full text: https://www.apache.org/licenses/LICENSE-2.0
CC0 1.0: https://creativecommons.org/publicdomain/zero/1.0/

The files are unmodified generator output. To regenerate, run glad 2 with the options above
and replace `include/` and `src/` wholesale.
