// A small value written by one thread and read by any number of threads without locks: readers retry while a write
// is in progress. For values that must be read as a consistent whole, e.g. the MIDI time anchor {frame, ns,
// nsPerFrame, leadNs} (plan §9.1). The writer never waits; readers spin only across a concurrent write.
//
// The value is stored as relaxed atomic words, so the protocol is free of data races in the C++ memory model.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace base::rt
{
template <typename T>
class SeqLock
{
    static_assert(std::is_trivially_copyable_v<T>, "SeqLock holds plain data");
    using Word = std::uintptr_t;
    static constexpr std::size_t kWords = (sizeof(T) + sizeof(Word) - 1) / sizeof(Word);

public:
    SeqLock() noexcept { store(T {}); }
    explicit SeqLock(const T& initial) noexcept { store(initial); }

    // Writer thread only.
    void store(const T& value) noexcept { storePrefix<sizeof(T)>(value); }

    // Writer only. Leave a word-aligned suffix at its last published value. Readers still see one snapshot.
    template <std::size_t Bytes> void storePrefix(const T& value) noexcept
    {
        static_assert(Bytes <= sizeof(T) && (Bytes == sizeof(T) || Bytes % sizeof(Word) == 0));
        constexpr auto whole = Bytes / sizeof(Word);
        const auto* src = reinterpret_cast<const unsigned char*>(&value);
        const auto s = sequence_.load(std::memory_order_relaxed);
        sequence_.store(s + 1, std::memory_order_relaxed); // odd: write in progress
        std::atomic_thread_fence(std::memory_order_release);
        // No payload-sized stack copy. A word at a time keeps even unaligned input valid,
        // and the explicit group keeps the compiler from spilling an array of temporary words.
        const auto writeWord = [&](std::size_t i) {
            Word w;
            std::memcpy(&w, src + i * sizeof(Word), sizeof(w));
            words_[i].store(w, std::memory_order_relaxed);
        };
        constexpr std::size_t grouped = whole - whole % 4;
        for (std::size_t i = 0; i < grouped; i += 4)
        {
            writeWord(i);
            writeWord(i + 1);
            writeWord(i + 2);
            writeWord(i + 3);
        }
        for (std::size_t i = grouped; i < whole; ++i)
            writeWord(i);
        if constexpr (Bytes % sizeof(Word) != 0)
        {
            Word w {};
            std::memcpy(&w, src + whole * sizeof(Word), Bytes % sizeof(Word));
            words_[whole].store(w, std::memory_order_relaxed);
        }
        sequence_.store(s + 2, std::memory_order_release);
    }

    // Any thread.
    T load() const noexcept
    {
        T value;
        load(value);
        return value;
    }
    // Into a value the reader keeps: one copy, for a large T read often.
    void load(T& value) const noexcept { read<0, sizeof(T)>(reinterpret_cast<unsigned char*>(&value)); }

    // One field, `Offset` bytes into T (offsetof), without copying the rest.
    template <std::size_t Offset, typename Field> Field loadField() const noexcept
    {
        static_assert(std::is_trivially_copyable_v<Field> && Offset + sizeof(Field) <= sizeof(T));
        constexpr std::size_t first = Offset / sizeof(Word) * sizeof(Word);
        constexpr std::size_t bytes = Offset + sizeof(Field) - first;
        std::array<unsigned char, bytes> raw;
        read<first, bytes>(raw.data());
        Field field;
        std::memcpy(static_cast<void*>(&field), raw.data() + (Offset - first), sizeof(Field));
        return field;
    }

private:
    // Bytes [First, First + Bytes) of the value, First on a word. Again while a write overlaps, so `out` ends whole.
    template <std::size_t First, std::size_t Bytes> void read(unsigned char* out) const noexcept
    {
        constexpr std::size_t from = First / sizeof(Word), whole = Bytes / sizeof(Word);
        for (;;)
        {
            const auto before = sequence_.load(std::memory_order_acquire);
            if ((before & 1u) != 0)
                continue;
            for (std::size_t i = 0; i < whole; ++i)
            {
                const Word w = words_[from + i].load(std::memory_order_relaxed);
                std::memcpy(out + i * sizeof(Word), &w, sizeof(w));
            }
            if constexpr (Bytes % sizeof(Word) != 0)
            {
                const Word w = words_[from + whole].load(std::memory_order_relaxed);
                std::memcpy(out + whole * sizeof(Word), &w, Bytes % sizeof(Word));
            }
            std::atomic_thread_fence(std::memory_order_acquire);
            if (sequence_.load(std::memory_order_relaxed) == before)
                return;
        }
    }

    std::atomic<std::uint32_t> sequence_ {0};
    std::array<std::atomic<Word>, kWords> words_ {};
};
} // namespace base::rt
