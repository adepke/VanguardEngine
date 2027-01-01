project "lz4"
	language "C"
	kind "StaticLib"

	location "../../../Build/ThirdParty/lz4/Generated"
	buildlog "../../../Build/Logs/Lz4BuildLog.log"
	objdir "../../../Build/ThirdParty/lz4/Intermediate/%{cfg.platform}_%{cfg.buildcfg}"
	targetdir "../../../Build/ThirdParty/lz4/Bin/%{cfg.platform}_%{cfg.buildcfg}"

	targetname "lz4"

	staticruntime "Off"

	-- Only the block format, the rest is for .lz4 files and slower compression.
	files { "lz4.c", "lz4.h" }
