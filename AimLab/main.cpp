#include "pch.h"
#include "Framework.h"
#include "TitleScene.h"

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
	try
	{
		// Visual Studio와 탐색기 모두 실행 파일 폴더를 기준으로 리소스를 읽습니다.
		std::array<wchar_t, 32768> executable{};
		DWORD length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));

		if (length == 0 || length >= executable.size())
		{
			throw std::runtime_error("Cannot locate executable");
		}

		std::filesystem::current_path(std::filesystem::path(executable.data()).parent_path());

		std::string address = "127.0.0.1";
		Framework framework(address);
		auto scene = std::make_unique<TitleScene>(address);
		char programName[] = "AimLab";
		char* glutArgv[] = {programName, nullptr};
		int glutArgc = 1;
		return framework.Run(glutArgc, glutArgv, std::move(scene));
	}
	catch (const std::exception& error)
	{
		MessageBoxA(nullptr, error.what(), "AimLab", MB_OK | MB_ICONERROR);
		return 1;
	}
}
