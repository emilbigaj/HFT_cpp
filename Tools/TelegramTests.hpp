#pragma once

// Telegram's path, URL encoding and config parse, as C# Tools/Telegram.cs and Provider/Context.cs GetTelegramFilePath.
// Sends nothing: the one Telegram built here has an empty queue and is disposed at once.

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

#include "Telegram.hpp"

inline bool TestTelegram()
{
	auto fail = [](const std::string& what)
	{
		std::cout << "FAIL: Telegram " << what << std::endl;
		return false;
	};

	if (Tools::GetTelegramFilePath("/srv/Servers/Realtime/CME", "Alert") != std::filesystem::path("/srv/Servers/Realtime/CME/Telegram/Alert.telegramconfig"))
		return fail("GetTelegramFilePath " + Tools::GetTelegramFilePath("/srv/Servers/Realtime/CME", "Alert").string());

	// Expected text is C#'s WebUtility.UrlEncode of the same string (.NET 10).
	const std::string text = "a b+c&d=e/f?g~h!i*j(k)l'm\"n\n\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80-_.:,;%#@[]{}|\\^`<>\r\t";
	const std::string expected = "a+b%2Bc%26d%3De%2Ff%3Fg%7Eh!i*j(k)l%27m%22n%0A%C3%A9%E2%82%AC%F0%9F%98%80-_.%3A%2C%3B%25%23%40%5B%5D%7B%7D%7C%5C%5E%60%3C%3E%0D%09";
	if (Tools::UrlEncode(text) != expected)
		return fail("UrlEncode " + Tools::UrlEncode(text));
	if (Tools::Telegram::GetEndpoint("-100123", "a b") != "sendMessage?chat_id=-100123&text=a+b")
		return fail("GetEndpoint " + Tools::Telegram::GetEndpoint("-100123", "a b"));

	const std::filesystem::path directoryPath = std::filesystem::temp_directory_path() / ("ToolsTests.Telegram." + std::to_string(getpid()));
	const std::filesystem::path configFilePath = Tools::GetTelegramFilePath(directoryPath, "Alert");
	std::filesystem::create_directories(configFilePath.parent_path());
	auto write = [&](const std::string& content)
	{
		std::ofstream(configFilePath, std::ios::binary | std::ios::trunc) << content;
	};
	auto throws = [&]()
	{
		try { Tools::Telegram telegram(configFilePath); }
		catch (const std::exception&) { return true; }
		return false;
	};

	bool ok = true;
	if (!throws())
		ok = fail("missing file did not throw");
	write("not json");
	if (ok && !throws())
		ok = fail("non-JSON file did not throw");
	write("{ \"ApiToken\": \"0:FAKE\", \"ChatId\": \"\" }");
	if (ok && !throws())
		ok = fail("empty ChatId did not throw");
	write("{ \"ApiToken\": \"\", \"ChatId\": \"-1\" }");
	if (ok && !throws())
		ok = fail("empty ApiToken did not throw");
	write("{ \"ApiToken\": \"0:FAKE\" }");
	if (ok && !throws())
		ok = fail("missing ChatId did not throw");
	write("{ \"ApiToken\": \"0:FAKE\", \"ChatId\": \"-1\", }");
	if (ok)
	{
		try
		{
			Tools::Telegram telegram(configFilePath);
			telegram.Dispose();
		}
		catch (const std::exception& exception)
		{
			ok = fail(std::string("valid file threw: ") + exception.what());
		}
	}

	std::filesystem::remove_all(directoryPath);
	return ok;
}
