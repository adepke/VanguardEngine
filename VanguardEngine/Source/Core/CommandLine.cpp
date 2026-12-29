// Copyright (c) 2019-2022 Andrew Depke

#include <Core/CommandLine.h>
#include <Core/Globals.h>
#include <Core/Misc.h>
#include <Core/ConsoleVariable.h>
#include <Utility/StringTools.h>

#include <string>
#include <algorithm>
#include <limits>
#include <cwchar>
#include <cwctype>

void ParseCommandLineOptions(const std::vector<std::wstring>& args)
{
	auto& options = GCommandLineOptions;
	options = CommandLineOptions{};

	options.valid = true;

	// Skip the executable.
	for (size_t i = 1; i < args.size(); ++i)
	{
		const std::wstring& arg = args[i];

		// Consumes and returns the next token as the value for the current flag.
		const auto NextValue = [&args, &i, &options](std::wstring& out) -> bool
		{
			if (i + 1 >= args.size())
			{
				options.valid = false;
				return false;
			}
			out = args[++i];
			return true;
		};

		const auto NextInteger = [&NextValue, &options](uint32_t& out)
		{
			std::wstring value;
			if (NextValue(value))
			{
				wchar_t* end = nullptr;
				const unsigned long parsed = std::wcstoul(value.c_str(), &end, 10);
				if (end == value.c_str() || end == nullptr || *end != L'\0')
				{
					options.valid = false;
				}
				else
				{
					out = static_cast<uint32_t>(parsed);
				}
			}
		};

		if (arg == VGText("--headless"))
		{
			options.headless = true;
		}
		else if (arg == VGText("--output"))
		{
			std::wstring value;
			if (NextValue(value))
			{
				options.output = std::filesystem::path{ value };
			}
		}
		else if (arg == VGText("--delay"))
		{
			NextInteger(options.delayFrames);
		}
		else if (arg == VGText("--pathtrace"))
		{
			options.pathTrace = true;
		}
		else if (arg == VGText("--samples"))
		{
			NextInteger(options.samples);
		}
		else if (arg == VGText("--scene"))
		{
			std::wstring value;
			if (NextValue(value))
			{
				options.scene = std::filesystem::path{ value };
			}
		}
		else if (arg == VGText("--pix"))
		{
			options.pix = true;
		}
		else if (arg == VGText("--profile"))
		{
			options.profile = true;
		}
		else if (arg == VGText("--cvar"))
		{
			// Format: name=value
			std::wstring value;
			if (NextValue(value))
			{
				const auto equals = value.find(L'=');
				if (equals == std::wstring::npos || equals == 0 || equals + 1 >= value.size())
				{
					options.valid = false;
				}
				else
				{
					options.cvarOverrides.push_back(CommandLineCvarOverride{
						.name = value.substr(0, equals),
						.value = value.substr(equals + 1)
					});
				}
			}
		}
	}

	// Check output is a supported image format.
	if (options.output.has_value())
	{
		const auto extension = options.output->extension().wstring();
		if (extension != VGText(".png") && extension != VGText(".pfm"))
		{
			options.valid = false;
		}
	}

	// The limit is what fits into a cvar.
	if (options.samples == 0 || options.samples > static_cast<uint32_t>(std::numeric_limits<int>::max()))
	{
		options.valid = false;
	}

	// Headless requires an ouput path.
	if (options.headless && !options.output.has_value())
	{
		options.valid = false;
	}

	// Register all of the cvar overrides.
	for (const auto & override : options.cvarOverrides)
	{
		CvarManager::Get().AddOverride(WideStr2Str(override.name), WideStr2Str(override.value));
	}
}
