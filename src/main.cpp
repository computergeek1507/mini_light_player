#include "miniplayer.h"

#include <charconv>
#include <cstdio>
#include <exception>
#include <string>
#include <vector>

namespace
{
	void PrintUsage(char const* exe)
	{
		printf("mini_light_player - fseq show player\n\n");
		printf("Usage: %s <show_folder> [sequence.fseq] [media_file] [--multisync] [--tui]\n", exe);
		printf("       %s <show_folder> --web[=port] [--multisync]\n\n", exe);
		printf("  show_folder   xLights show directory holding xlights_networks.xml\n");
		printf("  sequence.fseq optional sequence to play immediately; may be a path\n");
		printf("                or a name relative to the show folder. Without it the\n");
		printf("                player follows the schedules in mini_light_player.json\n");
		printf("                (or scottplayer.json, for an existing show)\n");
		printf("  media_file    optional audio file overriding the one named in the fseq\n");
		printf("  --web[=port]  serve the web interface for uploading files and editing\n");
		printf("                playlists and schedules, on port 8080 unless given,\n");
		printf("                or the next free one up to 8089\n");
		printf("  --multisync   act as an FPP multisync master\n");
		printf("  --tui         show a live terminal status dashboard instead of\n");
		printf("                plain log lines (only in builds with TUI support)\n");
	}
}

int main(int argc, char *argv[])
{
	char const* const exe = argc > 0 ? argv[0] : "mini_light_player";

	bool multisync{ false };
	bool tui{ false };
	int webPort{ 0 };
	bool anyPort{ false };
	std::vector<std::string> positional;

	for (int i = 1; i < argc; ++i)
	{
		std::string const arg = argv[i];
		if (arg == "--multisync")
		{
			multisync = true;
		}
		else if (arg == "--tui")
		{
			tui = true;
		}
		else if (arg == "--web")
		{
			webPort = 8080;
			anyPort = true;
		}
		else if (arg.rfind("--web=", 0) == 0)
		{
			char const* const end = arg.data() + arg.size();
			auto const [parsed, error] = std::from_chars(arg.data() + 6, end, webPort);
			if (error != std::errc() || parsed != end || webPort < 1 || webPort > 65535)
			{
				printf("Not a port number: %s\n", arg.c_str() + 6);
				return 1;
			}
			anyPort = false;
		}
		else if (arg == "--help" || arg == "-h")
		{
			PrintUsage(exe);
			return 0;
		}
		else if (arg.rfind("--", 0) == 0)
		{
			printf("Unknown option: %s\n\n", arg.c_str());
			PrintUsage(exe);
			return 1;
		}
		else
		{
			positional.push_back(arg);
		}
	}

	if (positional.empty())
	{
		PrintUsage(exe);
		return 1;
	}

	if (webPort != 0 && (tui || positional.size() >= 2))
	{
		printf("--web cannot be combined with --tui or with playing a single sequence\n");
		return 1;
	}

	try
	{
		MiniPlayer player(positional[0], tui);
		player.SetMultisync(multisync);

		if (positional.size() >= 2)
		{
			player.PlayOnce(positional[1], positional.size() >= 3 ? positional[2] : std::string());
		}

		if (webPort != 0)
		{
			player.StartWeb(webPort, anyPort ? webPort + 9 : webPort, multisync);
		}

		player.Run();
	}
	catch (std::exception const& ex)
	{
		printf("MiniPlayer error: %s\n", ex.what());
		return 1;
	}
	catch (...)
	{
		printf("MiniPlayer error: unknown exception\n");
		return 1;
	}
	return 0;
}
