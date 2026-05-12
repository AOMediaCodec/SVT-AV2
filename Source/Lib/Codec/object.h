/*
* Copyright(c) 2019 Intel Corporation
*
* This source code is subject to the terms of the BSD 2 Clause License and
* the Alliance for Open Media Patent License 1.0. If the BSD 2 Clause License
* was not distributed with this source code in the LICENSE file, you can
* obtain it at https://www.aomedia.org/license/software-license. If the Alliance for Open
* Media Patent License 1.0 was not distributed with this source code in the
* PATENTS file, you can obtain it at https://www.aomedia.org/license/patent-license.
*/
#ifndef object_h
#define object_h
#include <stdlib.h>

#include "svt_av2_enc.h"
#include "svt_malloc.h"

/*typical usage like this.

  typedef A {
      Dctor dctor;
      //...
  };

  a_dctor(void* p)
  {
      A* a = (A*)p;
      //free everything allocated by A;
  }

  a_ctor(A* a)
  {
      //this not need if you do not need a deconsturctor.
      a->dctor = a_dctor;
      //consturct everything
  }

  A* o;
  SVT_NEW(o, a_ctor);
  //...
  EB_RELEASE(o);

}
*/

typedef void (*Dctor)(void* pobj);

#define SVT_DELETE_UNCHECKED(pobj) \
    do {                           \
        if ((pobj)->dctor)         \
            (pobj)->dctor(pobj);   \
        SVT_FREE((pobj));          \
    } while (0)

//trick: to support zero param constructor
#define SVT_VA_ARGS(...) , ##__VA_ARGS__

#define SVT_NO_THROW_NEW(pobj, ctor, ...)              \
    do {                                               \
        SvtErrorType err;                              \
        size_t       size = sizeof(*pobj);             \
        SVT_NO_THROW_CALLOC(pobj, 1, size);            \
        if (pobj) {                                    \
            err = ctor(pobj SVT_VA_ARGS(__VA_ARGS__)); \
            if (err != SVT_ErrorNone)                  \
                SVT_DELETE_UNCHECKED(pobj);            \
        }                                              \
    } while (0)

#define SVT_NEW(pobj, ctor, ...)                   \
    do {                                           \
        SvtErrorType err;                          \
        size_t       size = sizeof(*pobj);         \
        SVT_CALLOC(pobj, 1, size);                 \
        err = ctor(pobj SVT_VA_ARGS(__VA_ARGS__)); \
        if (err != SVT_ErrorNone) {                \
            SVT_DELETE_UNCHECKED(pobj);            \
            return err;                            \
        }                                          \
    } while (0)

#define SVT_DELETE(pobj)                \
    do {                                \
        if (pobj)                       \
            SVT_DELETE_UNCHECKED(pobj); \
    } while (0)

#define SVT_DELETE_PTR_ARRAY(pa, count)   \
    do {                                  \
        uint32_t i;                       \
        if (pa) {                         \
            for (i = 0; i < count; i++) { \
                SVT_DELETE(pa[i]);        \
            }                             \
            SVT_FREE(pa);                 \
        }                                 \
    } while (0)

#undef EB_DELETE_UNCHECK //do not use this outside
//#undef SVT_VA_ARGS

#endif //object_h
