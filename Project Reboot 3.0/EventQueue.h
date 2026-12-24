#pragma once

// Hands button clicks from the window thread to the game thread.

#include <mutex>
#include <string>
#include <vector>

namespace EventQueue
{
	// menu.txt and one .txt file per event.
	inline const char* Folder = "E:\\retrac\\event-menu\\events";
	inline const char* Menu = "E:\\retrac\\event-menu\\menu.txt";

	inline std::mutex Lock;
	inline std::vector<std::string> Requests;

	// One or more commands separated by ';'.
	inline void Push(const std::string& Command)
	{
		std::lock_guard<std::mutex> Guard(Lock);
		Requests.push_back(Command);
	}

	inline std::vector<std::string> Take()
	{
		std::lock_guard<std::mutex> Guard(Lock);
		std::vector<std::string> Taken;
		Taken.swap(Requests);
		return Taken;
	}
}
