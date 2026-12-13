#pragma once

#include<atomic>
#include<immintrin.h>

class TAS
{
    std::atomic_flag flag{};

public:
    void lock()
    {
        while(flag.test_and_set()){}
    }

    void unlock()
    {
        flag.clear();
    }
};

class TTAS
{
    std::atomic_flag flag{};

public:
    void lock()
    {
        while(flag.test_and_set())
            while(flag.test()){}
    }

    void unlock()
    {
        flag.clear();
    }
};

class TTASPause
{
    std::atomic_flag flag{};

public:
    void lock()
    {
        while(flag.test_and_set())
            while(flag.test())
                _mm_pause();
    }

    void unlock()
    {
        flag.clear();
    }
};
