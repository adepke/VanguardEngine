project "etcpak"
	language "C++"
	kind "StaticLib"

	location "../../../Build/ThirdParty/etcpak/Generated"
	buildlog "../../../Build/Logs/EtcpakBuildLog.log"
	objdir "../../../Build/ThirdParty/etcpak/Intermediate/%{cfg.platform}_%{cfg.buildcfg}"
	targetdir "../../../Build/ThirdParty/etcpak/Bin/%{cfg.platform}_%{cfg.buildcfg}"

	targetname "etcpak"

	staticruntime "Off"
	optimize "Speed"  -- Important to always optimize to reduce asset encoding time.

	defines { "NOMINMAX" }

	-- Having issues with AVX2 encoder, so only use BC7 right now.
	files { "bc7enc.cpp", "bc7enc.h" }

	-- Optimizing selects the release runtime by default, which would not link with the engine.
	filter { "configurations:not Release" }
		runtime "Debug"

	filter {}
