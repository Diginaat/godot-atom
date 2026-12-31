#pragma once

// Included before everything else in the code that prepares shaders. O3DE's messages are left out of a release build, but here
// they tell what is wrong in a shader.
#include <AzCore/Debug/Trace.h>

#undef AZ_Assert
#undef AZ_Error
#undef AZ_Warning

#define AZ_Assert(expression, ...)                                                                                      \
    if (!(expression))                                                                                                  \
    {                                                                                                                   \
        AZ::Debug::Trace::Instance().Error(__FILE__, __LINE__, __func__, "Atom", __VA_ARGS__);                          \
    }
#define AZ_Error(window, expression, ...)                                                                               \
    if (!(expression))                                                                                                  \
    {                                                                                                                   \
        AZ::Debug::Trace::Instance().Error(__FILE__, __LINE__, __func__, window, __VA_ARGS__);                          \
    }
#define AZ_Warning(window, expression, ...)                                                                             \
    if (!(expression))                                                                                                  \
    {                                                                                                                   \
        AZ::Debug::Trace::Instance().Warning(__FILE__, __LINE__, __func__, window, __VA_ARGS__);                        \
    }
