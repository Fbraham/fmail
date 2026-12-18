#pragma once
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
# define WIN32_LEAN_AND_MEAN
#endif // !WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
# define NOMINMAX
#endif // !NOMINMAX
#include<winSock2.h>
#include<wS2tcpip.h>
#include<windows.h>
#include<bcrypt.h>
#endif