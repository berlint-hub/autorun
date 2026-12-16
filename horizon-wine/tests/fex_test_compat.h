/* The FEX core checks (check-fex-core.sh) build against FEX-2612.1 with
 * horizon-2612.patch, and still against FEX-2609 with horizon.patch and
 * FEX-2611.1 with the patch of before. These pick, at compile time, the API of
 * the release in WINE_NX_FEX_DIR. */
#pragma once

#include <FEXCore/Core/Context.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <csetjmp>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <type_traits>

/* FEX-2611 keeps the host type with the process's features. */
template <typename Features, typename Type>
inline void fex_test_set_host_type( Features &features, Type type )
{
    if constexpr (requires { features.ProcessFeatures.HostType; }) features.ProcessFeatures.HostType = type;
    else features.HostType = type;
}

/* FEX-2611's code buffer is told whether to name its mapping. The buffer can
 * be neither copied nor moved: it is returned as it is made. */
template <typename Buffer>
inline Buffer fex_test_code_buffer( std::size_t size )
{
    if constexpr (std::is_constructible_v<Buffer, std::size_t, bool, std::size_t>) return Buffer( size, false );
    else return Buffer( size );
}

/* FEX-2611 keeps SVE with the process's features, behind accessors. */
template <typename Features>
inline bool fex_test_sve128( const Features &features )
{
    if constexpr (requires { features.ProcessFeatures.SupportsSVE128; }) return features.ProcessFeatures.SupportsSVE128;
    else return features.SupportsSVE128;
}

template <typename Features>
inline bool fex_test_sve256( const Features &features )
{
    if constexpr (requires { features.ProcessFeatures.SupportsSVE256; }) return features.ProcessFeatures.SupportsSVE256;
    else return features.SupportsSVE256;
}

/* A host check that ends its guest code at HLT (EnableExitOnHLT) needs the
 * fault path: FEX-2611's fault-free path for ARM64EC calls the frontend's
 * SynchronousExceptionHandler instead, which only the ARM64EC module installs. */
template <typename Features>
inline void fex_test_fault_path( Features &features )
{
    if constexpr (requires { features.ProcessFeatures.SupportsFaultFreeSynchronousFaults; })
        features.ProcessFeatures.SupportsFaultFreeSynchronousFaults = false;
}

/* FEX-2612 has no EnableExitOnHLT: HLT reaches the frontend's
 * SynchronousExceptionHandler as a fault of the guest, as FEX's own
 * TestHarnessRunner has it. fex_test_exit_on_hlt asks for the option where it
 * is; fex_test_execute runs a thread up to its HLT either way. */
template <typename Context>
inline void fex_test_exit_on_hlt( Context &context )
{
    if constexpr (requires { context.EnableExitOnHLT(); }) context.EnableExitOnHLT();
}

namespace fex_test_halt {
inline thread_local jmp_buf back;

[[noreturn]] inline void halted( FEXCore::Context::Context *, FEXCore::Core::CpuStateFrame *frame )
{
    if (*reinterpret_cast<const uint8_t *>( frame->State.rip ) != 0xf4) std::abort();
    longjmp( back, 1 );
}
} // namespace fex_test_halt

template <typename Context>
inline void fex_test_execute( Context &context, FEXCore::Core::InternalThreadState *thread )
{
    if constexpr (requires { context.EnableExitOnHLT(); }) context.ExecuteThread( thread );
    else
    {
        thread->CurrentFrame->Pointers.SynchronousExceptionHandler = reinterpret_cast<uintptr_t>( &fex_test_halt::halted );
        if (setjmp( fex_test_halt::back )) return;
        context.ExecuteThread( thread );
        std::abort();
    }
}
