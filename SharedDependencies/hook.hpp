#pragma once

// Inline function hooks: Microsoft Detours on Windows, safetyhook on Linux.
//
//   hook::Transaction hooks;
//   hooks.Attach(oFunction, &hkFunction);   // oFunction holds the target, then the trampoline
//   hooks.Commit();                         // also done by the destructor

#include <type_traits>

#ifdef _WIN32
#include <detours.hpp>
#else
#include <mutex>
#include <safetyhook.hpp>
#include <vector>
#endif

namespace hook
{
#ifndef _WIN32
    namespace detail {
        // Hooks stay installed for the life of the process.
        inline std::vector<safetyhook::InlineHook>& Installed()
        {
            static std::vector<safetyhook::InlineHook> hooks;
            return hooks;
        }

        inline std::mutex& InstalledMutex()
        {
            static std::mutex mutex;
            return mutex;
        }
    }
#endif

    class Transaction
    {
    public:
        Transaction()
        {
#ifdef _WIN32
            DetourTransactionBegin();
            DetourUpdateThread(GetCurrentThread());
#endif
        }

        Transaction(const Transaction&) = delete;
        Transaction& operator=(const Transaction&) = delete;

        ~Transaction() { Commit(); }

        // Hooks original with detour. On success original points at a trampoline to the unhooked function.
        template <class Fn, class = std::enable_if_t<std::is_function_v<Fn>>>
        bool Attach(Fn*& original, Fn* detour)
        {
            if (!original || !detour || committed_)
                return false;
#ifdef _WIN32
            return DetourAttach(&reinterpret_cast<PVOID&>(original), reinterpret_cast<PVOID>(detour)) == NO_ERROR;
#else
            // Created disabled so original already holds the trampoline when the first call comes in.
            auto hook = safetyhook::create_inline(reinterpret_cast<void*>(original), reinterpret_cast<void*>(detour),
                safetyhook::InlineHook::StartDisabled);
            if (!hook)
                return false;

            original = hook.template original<Fn*>();
            std::lock_guard<std::mutex> lk(detail::InstalledMutex());
            detail::Installed().push_back(std::move(hook));
            pending_.push_back(&detail::Installed().back() - detail::Installed().data());
            return true;
#endif
        }

        void Commit()
        {
            if (committed_)
                return;
            committed_ = true;
#ifdef _WIN32
            DetourTransactionCommit();
#else
            std::lock_guard<std::mutex> lk(detail::InstalledMutex());
            for (const size_t index : pending_)
                (void)detail::Installed()[index].enable();
#endif
        }

    private:
        bool committed_ = false;
#ifndef _WIN32
        std::vector<size_t> pending_;
#endif
    };
}
