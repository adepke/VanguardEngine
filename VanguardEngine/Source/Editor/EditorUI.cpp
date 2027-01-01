// Copyright (c) 2019-2022 Andrew Depke

#include <Editor/EditorUI.h>
#include <Rendering/Device.h>
#include <Rendering/Renderer.h>
#include <Rendering/RenderGraphResourceManager.h>
#include <Core/CoreComponents.h>
#include <Rendering/RenderComponents.h>
#include <Asset/AssetComponents.h>
#include <Asset/AssetLoader.h>
#include <Asset/AssetManager.h>
#include <Editor/EntityReflection.h>
#include <Editor/ImGuiExtensions.h>
#include <Editor/CvarHelpers.h>
#include <Editor/Picking.h>
#include <Rendering/Base.h>
#include <Rendering/Atmosphere.h>
#include <Rendering/Clouds.h>
#include <Rendering/Bloom.h>
#include <Rendering/ClusteredLightCulling.h>
#include <Rendering/DebugDraw.h>
#include <Rendering/CommandList.h>
#include <Rendering/Resource.h>
#include <Core/Config.h>
#include <Rendering/Object.h>
#include <Asset/MeshGeometryUtils.h>
#include <Utility/Math.h>
#include <Utility/StringTools.h>

#include <imgui_internal.h>
#include <ImGuizmo.h>
#include <IconsFontAwesome5.h>
#include <stb_image_write.h>

#include <algorithm>
#include <numeric>
#include <limits>
#include <string>
#include <sstream>
#include <optional>
#include <cstring>

void EditorUI::DrawMenu()
{
	if (ImGui::BeginMenuBar())
	{
		if (ImGui::BeginMenu("View"))
		{
			ImGui::MenuItem("Controls", nullptr, &controlsOpen);
			ImGui::MenuItem("Console", "F2", &consoleOpen);
			ImGui::MenuItem("Entity Hierarchy", nullptr, &entityHierarchyOpen);
			ImGui::MenuItem("Entity Properties", nullptr, &entityPropertyViewerOpen);
			ImGui::MenuItem("Metrics", nullptr, &metricsOpen);
			ImGui::MenuItem("Render Graph", nullptr, &renderGraphOpen);
			ImGui::MenuItem("Atmosphere Controls", nullptr, &atmosphereControlsOpen);
			ImGui::MenuItem("Bloom Controls", nullptr, &bloomControlsOpen);
			ImGui::MenuItem("Shadow Controls", nullptr, &shadowControlsOpen);
			ImGui::MenuItem("Path Tracer Controls", nullptr, &pathTracerControlsOpen);
			ImGui::MenuItem("Render Visualizer", nullptr, &renderVisualizerOpen);
			ImGui::MenuItem("Scene Selector", nullptr, &sceneSelectorOpen);
			ImGui::MenuItem("Models", nullptr, &modelBrowserOpen);

			ImGui::EndMenu();
		}

		if (ImGui::BeginMenu("Window"))
		{
			ImGui::MenuItem("Fullscreen", nullptr, &fullscreen);

			ImGui::EndMenu();
		}

		ImGui::EndMenuBar();
	}
}

void EditorUI::DrawFrameTimeHistory()
{
	// Compute statistics.
	const auto [min, max] = std::minmax_element(frameTimes.begin(), frameTimes.end());
	const auto mean = std::accumulate(frameTimes.begin(), frameTimes.end(), 0) / static_cast<float>(frameTimes.size());

	auto* window = ImGui::GetCurrentWindow();
	auto& style = ImGui::GetStyle();

	const auto frameWidth = ImGui::GetContentRegionAvail().x - window->WindowPadding.x - ImGui::CalcTextSize("Mean: 00.000").x;
	const auto frameHeight = (ImGui::GetTextLineHeight() + style.ItemSpacing.y) * 3.f + 10.f;  // Max, mean, min.

	const ImRect frameBoundingBox = { window->DC.CursorPos, window->DC.CursorPos + ImVec2{ frameWidth, frameHeight } };

	ImGui::ItemSize(frameBoundingBox, style.FramePadding.y);
	if (!ImGui::ItemAdd(frameBoundingBox, 0))  // Don't support navigation to the frame.
	{
		return;
	}

	ImGui::RenderFrame(frameBoundingBox.Min, frameBoundingBox.Max, ImGui::GetColorU32(ImGuiCol_FrameBg), true, style.FrameRounding);

	// Internal region for rendering the plot lines.
	const ImRect frameRenderSpace = { frameBoundingBox.Min + style.FramePadding, frameBoundingBox.Max - style.FramePadding };

	// Adaptively update the sample count.
	frameTimeHistoryCount = frameRenderSpace.GetWidth() / 2.f;

	if (frameTimes.size() > 1)
	{
		// Pad out the min/max range.
		const auto range = std::max((*max - *min) + 5.f, 20.f);

		const ImVec2 lineSize = { frameRenderSpace.GetWidth() / (frameTimes.size() - 1), frameRenderSpace.GetHeight() / (range * 2.f) };
		const auto lineColor = ImGui::ColorConvertFloat4ToU32(style.Colors[ImGuiCol_PlotLines]);

		for (int i = 0; i < frameTimes.size() - 1; ++i)  // Don't draw the final point.
		{
			window->DrawList->AddLine(
				{ frameRenderSpace.Min.x + (lineSize.x * i), frameRenderSpace.Min.y + (frameRenderSpace.GetHeight() / 2.f) + (mean - frameTimes[i]) * lineSize.y },
				{ frameRenderSpace.Min.x + (lineSize.x * (i + 1)), frameRenderSpace.Min.y + (frameRenderSpace.GetHeight() / 2.f) + (mean - frameTimes[i + 1]) * lineSize.y },
				lineColor);
		}
	}

	if (min != frameTimes.end() && max != frameTimes.end())
	{
		ImGui::SameLine();
		ImGui::BeginGroup();

		ImGui::Text("Max:  %.3f", *max / 1000.f);
		ImGui::Text("Mean: %.3f", mean / 1000.f);
		ImGui::Text("Min:  %.3f", *min / 1000.f);

		ImGui::EndGroup();
	}
}

void EditorUI::DrawRenderOverlayTools(RenderDevice* device, const ImVec2& min, const ImVec2& max)
{
	const auto toolsWindowFlags =
		ImGuiWindowFlags_NoDecoration |
		ImGuiWindowFlags_NoScrollWithMouse |
		//ImGuiWindowFlags_NoBackground |
		ImGuiWindowFlags_NoSavedSettings |
		ImGuiWindowFlags_NoFocusOnAppearing |
		ImGuiWindowFlags_NoNav |
		//ImGuiWindowFlags_NoInputs |
		ImGuiWindowFlags_NoDocking;

	enum class ToolPosition
	{
		Bottom,
		Right
	};

	ImVec2 toolWindowSize = { 100, 100 };
	ToolPosition position = ToolPosition::Bottom;

	switch (activeOverlay)
	{
	case RenderOverlay::Clusters:
		toolWindowSize = { 480, 50 };
		position = ToolPosition::Bottom;
		break;
	case RenderOverlay::HiZ:
		toolWindowSize = { 70, 300 };
		position = ToolPosition::Right;
		break;
	}

	const auto padding = 15.f;
	const auto windowBase = ImGui::GetWindowPos();  // Not sure why we need this, oh well.

	switch (position)
	{
	case ToolPosition::Bottom:
		ImGui::SetNextWindowPos({ windowBase.x + (max.x - min.x - toolWindowSize.x) * 0.5f, max.y - toolWindowSize.y - padding });
		break;
	case ToolPosition::Right:
		ImGui::SetNextWindowPos({ max.x - toolWindowSize.x - padding, windowBase.y + (max.y - min.y - toolWindowSize.y) * 0.5f });
		break;
	}

	if (ImGui::BeginChildFrame(ImGui::GetID("Render Overlay Tools"), toolWindowSize, toolsWindowFlags))
	{
		auto style = ImGui::GetStyle();

		switch (activeOverlay)
		{
		case RenderOverlay::Clusters:
		{
			// Color scale.

			const char* titleText = "Cluster froxel bins light count";
			const char* leftText = "0";
			char rightText[8];
			ImFormatString(rightText, std::size(rightText), "%i", *CvarGet("maxLightsPerFroxel", int));

			const auto titleSize = ImGui::CalcTextSize(titleText);
			const auto leftSize = ImGui::CalcTextSize(leftText);
			const auto rightSize = ImGui::CalcTextSize(rightText);

			ImGui::SetCursorPosX((toolWindowSize.x - titleSize.x) * 0.5f);
			ImGui::Text(titleText);

			const auto sceneViewportSize = max - min;
			const auto colorScaleSize = ImVec2{ toolWindowSize.x - std::max(leftSize.x, rightSize.x) * 2.f - style.FramePadding.x * 2.f - 4.f, 20.f };
			auto colorScalePosMin = ImGui::GetWindowPos();
			colorScalePosMin += { (toolWindowSize.x - colorScaleSize.x) * 0.5f, ImGui::GetCursorPosY() };
			auto* drawList = ImGui::GetWindowDrawList();
			drawList->AddRectFilledMultiColor(colorScalePosMin, colorScalePosMin + colorScaleSize, IM_COL32(0, 255, 0, 255), IM_COL32(255, 0, 0, 255), IM_COL32(255, 0, 0, 255), IM_COL32(0, 255, 0, 255));

			ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.f);
			ImGui::Text(leftText);

			ImGui::SameLine();
			ImGui::SetCursorPosX(toolWindowSize.x - rightSize.x - style.FramePadding.x);
			ImGui::Text(rightText);

			break;
		}

		case RenderOverlay::HiZ:
		{
			// Mip selector.

			const auto sceneViewportSize = sceneViewportMax - sceneViewportMin;
			char viewText[32];
			ImFormatString(viewText, std::size(viewText), "Depth\nPyramid\nLevel");
			const auto viewTextSize = ImGui::CalcTextSize(viewText);

			ImGui::Text(viewText);

			const auto& overlayComponent = device->GetResourceManager().Get(overlayTexture);
			const auto maxMip = std::min((int)std::floor(std::log2(std::max(overlayComponent.description.width, overlayComponent.description.height))) + 1, *CvarGet("hiZPyramidLevels", int));
			const auto sliderPad = 10.f;
			const auto sliderSize = ImVec2{ toolWindowSize.x - (style.FramePadding.x + sliderPad) * 2.f, toolWindowSize.y - viewTextSize.y - style.FramePadding.y * 2.f - style.ItemSpacing.y - 4.f };

			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + sliderPad);
			ImGui::VSliderInt("##HiZMipLevel", sliderSize, &hiZOverlayMip, 0, maxMip - 1);

			break;
		}

		default: break;
		}
	}

	ImGui::EndChild();

	// Render the remove overlay button.

	const char* buttonText = "Remove render overlay";
	const auto removePadding = ImGui::GetStyle().WindowPadding + ImGui::GetStyle().FramePadding;
	const auto overlayRemoveSize = ImGui::CalcTextSize(buttonText) + removePadding * 2.f + ImVec2{ 8.f, 8.f };

	ImGui::SetNextWindowPos(max - overlayRemoveSize - ImVec2{ 18, 18 });
	if (ImGui::BeginChildFrame(ImGui::GetID("Render Overlay Remove"), overlayRemoveSize, toolsWindowFlags))
	{
		auto style = ImGui::GetStyle();

		if (ImGui::Button(buttonText))
		{
			renderOverlayOnScene = false;
		}
	}

	ImGui::EndChildFrame();
}

void EditorUI::DrawRenderOverlayProxy(RenderDevice* device, const ImVec2& min, const ImVec2& max)
{
	if (renderOverlayOnScene && activeOverlay != RenderOverlay::None)
	{
		auto& style = ImGui::GetStyle();

		const auto proxyWindowFlags =
			ImGuiWindowFlags_NoDecoration |
			ImGuiWindowFlags_NoScrollWithMouse |
			ImGuiWindowFlags_NoBackground |
			ImGuiWindowFlags_NoSavedSettings |
			ImGuiWindowFlags_NoFocusOnAppearing |
			ImGuiWindowFlags_NoNav |
			ImGuiWindowFlags_NoInputs |
			ImGuiWindowFlags_NoDocking;

		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { 0, 0 });
		ImGui::BeginChildFrame(ImGui::GetID("Render Overlay Proxy"), { 0, 0 }, proxyWindowFlags);
		ImGui::PopStyleVar();  // Don't affect the tools window.

		auto* window = ImGui::GetCurrentWindow();

		ImGui::Image(device, overlayTexture, { 1.f, 1.f }, { sceneWidthUV, sceneHeightUV }, { 1.f + sceneWidthUV, 1.f + sceneHeightUV }, { 1.f, 1.f, 1.f, overlayAlpha });

		DrawRenderOverlayTools(device, min, max);

		ImGui::EndChildFrame();
	}
}

bool EditorUI::ExecuteCommand(const std::string& command)
{
	const auto assignment = command.find('=');
	const auto call = command.find("()");
	if (assignment == std::string::npos && call == std::string::npos)
	{
		return false;
	}

	const auto strip = [](const auto& str)
	{
		std::string result = str;
		const auto start = str.find_first_not_of(' ');
		const auto end = str.find_last_not_of(' ');
		if (end != std::string::npos)
		{
			result.erase(end + 1);
		}
		if (start != std::string::npos)
		{
			result.erase(0, start);
		}

		return result;
	};

	std::string cvar;
	std::string data;
	if (assignment != std::string::npos)
	{
		cvar = strip(command.substr(0, assignment));
		data = strip(command.substr(assignment + 1));
	}
	else
		cvar = strip(command.substr(0, call));

	if (cvar.size() == 0 || (assignment != std::string::npos && data.size() == 0))
	{
		return false;
	}

	std::transform(cvar.begin(), cvar.end(), cvar.begin(), [](auto c)
	{
		return std::tolower(c);
	});

	std::optional<const Cvar*> cvarData;

	// Search for the proper capitalization.
	for (const auto& [key, cvarIt] : CvarManager::Get().cvars)
	{
		auto cvarName = cvarIt.name;
		std::transform(cvarName.begin(), cvarName.end(), cvarName.begin(), [](auto c)
		{
			return std::tolower(c);
		});

		if (cvarName == cvar)
		{
			cvarData = &cvarIt;
			break;
		}
	}

	if (!cvarData)
	{
		return false;
	}

	std::stringstream dataStream;
	dataStream << data;

	switch ((*cvarData)->type)
	{
	case Cvar::CvarType::Int:
	{
		int data;
		dataStream >> data;
		CvarManager::Get().SetVariable(entt::hashed_string::value((*cvarData)->name.c_str(), (*cvarData)->name.size()), data);
		break;
	}
	case Cvar::CvarType::Float:
	{
		float data;
		dataStream >> data;
		CvarManager::Get().SetVariable(entt::hashed_string::value((*cvarData)->name.c_str(), (*cvarData)->name.size()), data);
		break;
	}
	case Cvar::CvarType::Function:
	{
		CvarManager::Get().ExecuteVariable(entt::hashed_string::value((*cvarData)->name.c_str(), (*cvarData)->name.size()));
		break;
	}
	default:
		VGLogError(logEditor, "Attempted to execute cvar command with unknown type {}", (*cvarData)->type);
		return false;
	}

	return true;
}

void EditorUI::DrawConsole(entt::registry& registry, const ImVec2& min, const ImVec2& max)
{
	consoleClosedThisFrame = false;

	auto& io = ImGui::GetIO();
	static bool newPress = true;
	if (ImGui::IsKeyPressed(ImGuiKey_F2))
	{
		if (newPress)
		{
			consoleClosedThisFrame = consoleOpen;
			consoleOpen = !consoleOpen;
			newPress = false;
		}
	}
	else
	{
		newPress = true;
	}

	if (consoleOpen)
	{
		auto& style = ImGui::GetStyle();
		auto windowMin = min;
		auto windowMax = max;

		ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0);

		// Limit the height.
		const auto height = std::min(max.y - min.y, consoleHistoryHeight);
		windowMax.y = windowMin.y + height;

		constexpr auto frameColor = IM_COL32(20, 20, 20, 238);
		constexpr auto frameColorDark = IM_COL32(20, 20, 20, 242);
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 0, 0 });
		ImGui::PushStyleColor(ImGuiCol_FrameBg, frameColor);
		ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
		
		if (ImGui::BeginChildFrame(ImGui::GetID("Console History"), { windowMax.x - windowMin.x, height }, ImGuiWindowFlags_NoMove))
		{
			auto* window = ImGui::GetCurrentWindow();

			std::scoped_lock lock{ consoleMutex };

			ImGui::SetWindowFontScale(0.8f);
			for (const auto& message : consoleMessages)
			{
				ImGui::Text("%s", message.c_str());
			}
			ImGui::SetWindowFontScale(1.f);

			if (needsScrollUpdate)
			{
				ImGui::SetScrollHereY(1.f);
				needsScrollUpdate = false;
			}

			consoleFullyScrolled = ImGui::GetCursorPosY() - ImGui::GetScrollY() < 300.f;  // Near the bottom, autoscroll.
		}

		ImGui::EndChildFrame();
		ImGui::PopStyleColor();
		ImGui::PopStyleColor();
		ImGui::PopStyleVar();

		const auto inputBoxSize = consoleInputHeight;

		static char buffer[256] = { 0 };  // Input box text buffer.

		std::vector<std::pair<const Cvar*, size_t>> cvarMatches;
		if (buffer[0] != '\0')
		{
			std::string bufferStr = buffer;
			std::transform(bufferStr.begin(), bufferStr.end(), bufferStr.begin(), [](auto c)
			{
				return std::tolower(c);
			});

			for (const auto& [key, cvar] : CvarManager::Get().cvars)
			{
				auto cvarName = cvar.name;
				std::transform(cvarName.begin(), cvarName.end(), cvarName.begin(), [](auto c)
				{
					return std::tolower(c);
				});

				if (const auto pos = cvarName.find(bufferStr); pos != std::string::npos)
				{
					cvarMatches.emplace_back(&cvar, pos);
				}
			}
		}

		ImGui::PushStyleColor(ImGuiCol_FrameBg, frameColorDark);
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { 2, 2 });
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { 2, 0 });

		if (ImGui::BeginChildFrame(ImGui::GetID("Console Input"), { windowMax.x - windowMin.x, inputBoxSize }, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse))
		{
			const auto textBarStart = ImGui::GetCursorPos() + ImGui::GetWindowPos();

			// Draw hint triangle.
			const auto spacing = 6.f;
			const auto offset = 2.f;
			const auto p1 = ImVec2{ textBarStart.x + spacing, textBarStart.y + spacing - offset };
			const auto p2 = ImVec2{ textBarStart.x + spacing, textBarStart.y - spacing + inputBoxSize - offset };
			const auto p3 = ImVec2{ textBarStart.x - spacing + inputBoxSize, textBarStart.y + spacing + (inputBoxSize - 2.f * spacing) * 0.5f - offset };
			ImGui::GetWindowDrawList()->AddTriangleFilled(p1, p2, p3, IM_COL32(255, 255, 255, 245));

			const auto textCallback = [](ImGuiInputTextCallbackData* data) -> int
			{
				switch (data->EventFlag)
				{
				case ImGuiInputTextFlags_CallbackCompletion:
				{
					const char* wordEnd = data->Buf + data->CursorPos;
					const char* wordStart = wordEnd;
					while (wordStart > data->Buf)
					{
						const char c = wordStart[-1];
						if (c == ' ' || c == '\t' || c == ',' || c == ';')
							break;
						--wordStart;
					}

					// Raw matches are all possible, but autocomplete should only factor in matches that are currently equivalent.
					// Exception to this is one raw match with no exact match.
					const auto* rawMatches = (std::vector<std::pair<const Cvar*, size_t>>*)data->UserData;
					std::vector<std::string> matches;
					matches.reserve(rawMatches->size());
					for (const auto& match : *rawMatches)
					{
						if (match.second == 0)
							matches.emplace_back(match.first->name);
					}

					// Autocomplete to partial match.
					if (matches.size() == 0 && rawMatches->size() == 1)
					{
						matches.emplace_back(rawMatches->at(0).first->name);
					}

					if (matches.size() == 1)
					{
						data->DeleteChars((int)(wordStart - data->Buf), (int)(wordEnd - wordStart));
						data->InsertChars(data->CursorPos, matches[0].c_str());

						// If the cvar is a function, add (), otherwise add a space.

						auto matchIt = std::find_if(rawMatches->begin(), rawMatches->end(), [&matches](auto it)
						{
							return it.first->name == matches[0];
						});
						VGAssert(matchIt != rawMatches->end(), "Failed to find Cvar match in autocomplete.");
						const auto match = matchIt->first;

						if (match->type == Cvar::CvarType::Function)
						{
							data->InsertChars(data->CursorPos, "()");
						}
						else
						{
							data->InsertChars(data->CursorPos, " ");
						}
					}

					else if (matches.size() > 1)
					{
						int matchLength = wordEnd - wordStart;
						while (true)
						{
							int c = 0;
							bool allCandidatesMatches = true;
							for (int i = 0; i < matches.size() && allCandidatesMatches; ++i)
							{
								if (i == 0)
									c = toupper(matches[i][matchLength]);
								else if (c == 0 || c != toupper(matches[i][matchLength]))
									allCandidatesMatches = false;
							}
							if (!allCandidatesMatches)
								break;
							++matchLength;
						}

						if (matchLength > 0)
						{
							data->DeleteChars((int)(wordStart - data->Buf), (int)(wordEnd - wordStart));
							const auto matchString = matches[0].c_str();
							data->InsertChars(data->CursorPos, matchString, matchString + matchLength);
						}
					}

					break;
				}

				case ImGuiInputTextFlags_CallbackHistory:
				{
					// #TODO: History if empty, otherwise autocomplete.

					break;
				}
				}

				return 0;
			};

			const float hintSpacing = style.ItemSpacing.x + 25.f;
			ImGui::SetCursorPosX(hintSpacing);
			
			if (ImGui::IsWindowAppearing() || ImGui::IsItemDeactivatedAfterEdit())
			{
				registry.clear<ControlComponent>();
				ImGui::SetKeyboardFocusHere();
				consoleInputFocus = true;
			}

			ImGui::SetItemDefaultFocus();
			
			const auto inputFlags = ImGuiInputTextFlags_AutoSelectAll |
				ImGuiInputTextFlags_EnterReturnsTrue |
				ImGuiInputTextFlags_CallbackCompletion |
				ImGuiInputTextFlags_CallbackHistory;
			if (ImGui::InputTextEx("##", "", buffer, std::size(buffer), { windowMax.x - windowMin.x - hintSpacing, 0 }, inputFlags, textCallback, (void*)&cvarMatches))
			{
				if (ExecuteCommand(buffer))
				{
					buffer[0] = '\0';  // Clear the field.

					std::scoped_lock lock{ consoleMutex };
					needsScrollUpdate = true;
				}
			}

			// If the user unfocuses the input box, then IsItemDeactivated() will be 0 for a frame.
			// We need to lock out the recapture feature until the console is closed and reopened in this case.
			consoleInputFocus &= !ImGui::IsItemDeactivated() || ImGui::IsItemDeactivatedAfterEdit();
		}

		ImGui::EndChildFrame();
		ImGui::PopStyleVar();
		ImGui::PopStyleVar();

		const auto entries = cvarMatches.size();
		if (entries > 0)
		{
			const auto entrySize = ImGui::CalcTextSize("Dummy").y + style.ItemSpacing.y;
			const auto autocompBoxMaxHeight = entrySize * 4;
			const auto autocompBoxSize = std::min(entries * entrySize + 2.f * style.FramePadding.y, autocompBoxMaxHeight);

			if (ImGui::BeginChildFrame(ImGui::GetID("Console Autocomplete"), { 0, autocompBoxSize }))
			{
				const char* typeMap[] = {
					"Int",
					"Float",
					"Function"
				};

				for (const auto cvar : cvarMatches)
				{
					const auto lineStart = ImGui::GetCursorPosX();
					ImGui::Text(cvar.first->name.c_str());
					ImGui::SameLine();

					const auto cvarName = cvar.first->name.c_str();
					const auto cvarSize = cvar.first->name.size();

					switch (cvar.first->type)
					{
					case Cvar::CvarType::Int:
					{
						if (auto cvarValue = CvarManager::Get().GetVariable<int>(entt::hashed_string::value(cvarName, cvarSize)); cvarValue)
						{
							std::stringstream valueStream;
							valueStream << *cvarValue;
							ImGui::TextDisabled("= %s", valueStream.str().c_str());
							ImGui::SameLine();
						}
						break;
					}
					case Cvar::CvarType::Float:
					{
						if (auto cvarValue = CvarManager::Get().GetVariable<float>(entt::hashed_string::value(cvarName, cvarSize)); cvarValue)
						{
							std::stringstream valueStream;
							valueStream << *cvarValue;
							ImGui::TextDisabled("= %s", valueStream.str().c_str());
							ImGui::SameLine();
						}
						break;
					}
					case Cvar::CvarType::Function:
					{
						if (auto cvarValue = CvarManager::Get().GetVariable<CvarCallableType>(entt::hashed_string::value(cvarName, cvarSize)); cvarValue)
						{
							ImGui::TextDisabled("= <function>");
							ImGui::SameLine();
						}
						break;
					}
					}

					ImGui::SetCursorPosX(lineStart + 350.f);
					ImGui::TextDisabled(typeMap[(uint32_t)cvar.first->type]);
					ImGui::SameLine();
					ImGui::SetCursorPosX(lineStart + 430.f);
					ImGui::TextDisabled(cvar.first->description.c_str());
				}
			}

			ImGui::EndChildFrame();
		}

		ImGui::PopStyleColor();
		ImGui::PopStyleVar();
	}
}

void EditorUI::Update(RenderDevice& device, entt::registry& registry)
{
	if (fullscreen != Renderer::Get().window->IsFullscreen())
	{
		const auto [width, height] = Renderer::Get().GetResolution();
		Renderer::Get().window->SetSize(width, height, fullscreen);
	}

	UpdateVideoMemory(device);
	FlushPendingSave(device, registry);
}

void EditorUI::CaptureThumbnail(RenderDevice& device, CommandList& list, TextureHandle ldr)
{
	// Nothing to do unless a save is pending and we haven't already queued the copy this
	// frame.
	if (!pendingSavePath.has_value() || pendingSaveCaptureEnqueued)
	{
		return;
	}

	auto& resourceManager = device.GetResourceManager();
	if (!resourceManager.Valid(ldr))
	{
		return;
	}

	pendingSaveReadback = TextureCapture::Enqueue(device, list, ldr);
	pendingSaveCaptureEnqueued = pendingSaveReadback.valid;
}

void EditorUI::FlushPendingSave(RenderDevice& device, entt::registry& registry)
{
	// Only do real work once the copy has actually been recorded into a GPU command list.
	if (!pendingSavePath.has_value() || !pendingSaveCaptureEnqueued)
	{
		return;
	}

	const std::vector<uint8_t> pngBytes = TextureCapture::Resolve(device, pendingSaveReadback);

	Scene::Save(registry, *pendingSavePath, pngBytes);

	// Reset the state machine. Also invalidate the cached scene list so the newly-saved scene
	// (and its thumbnail) appear in the selector on the next frame.
	pendingSavePath.reset();
	pendingSaveCaptureEnqueued = false;

	refreshScenes = true;
}

void EditorUI::RefreshScenes(RenderDevice& device)
{
	// Mark any existing loaded scene thumbnails for cleanup.
	auto& resourceManager = device.GetResourceManager();
	for (auto& scene : loadedScenes)
	{
		if (resourceManager.Valid(scene.thumbnail))
		{
			resourceManager.AddFrameResource(device.GetFrameIndex(), scene.thumbnail);
		}
	}

	loadedScenes = Scene::List(device);
	refreshScenes = false;
}

std::filesystem::path EditorUI::PickNextNewScenePath() const
{
	// Find the next scene file name, of the format "new-N.scene".
	const auto baseDir = Config::scenesPath;
	auto candidate = baseDir / "new.scene";
	std::error_code ec;
	if (!std::filesystem::exists(candidate, ec))
	{
		return candidate;
	}
	for (int i = 1; i < 10000; ++i)
	{
		candidate = baseDir / ("new-" + std::to_string(i) + ".scene");
		if (!std::filesystem::exists(candidate, ec))
		{
			return candidate;
		}
	}
	return baseDir / "new.scene";
}

entt::entity EditorUI::DuplicateEntity(entt::registry& registry, entt::entity source)
{
	if (!registry.valid(source))
		return entt::null;

	const auto copy = registry.create();

	for (auto [id, storage] : registry.storage())
	{
		// Skip certain components/tags that are not allowed to be copied. Maybe there's some way to do this with traits instead?
		if (id == entt::type_hash<GpuSlotComponent>::value() || id == entt::type_hash<TransformDirtyComponent>::value())
		{
			continue;
		}

		if (storage.contains(source))
		{
			storage.push(copy, storage.value(source));
		}
	}

	// Give the copy a distinct name so it's easy to tell apart in the hierarchy.
	if (registry.all_of<NameComponent>(copy))
		registry.get<NameComponent>(copy).name += " Copy";

	return copy;
}

entt::entity EditorUI::CreateEntity(entt::registry& registry)
{
	const auto entity = registry.create();

	// Give it a starter transform component, since most entities will want this.
	registry.emplace<TransformComponent>(entity, ComputeSpawnTransform());

	return entity;
}

TransformComponent EditorUI::ComputeSpawnTransform(float distance) const
{
	// Spawn in front of the current camera.
	const auto inverseView = XMMatrixInverse(nullptr, globalViewMatrix);
	const auto cameraPosition = XMVector3TransformCoord(XMVectorZero(), inverseView);
	const auto cameraForward = XMVector3Normalize(XMVector3TransformNormal(XMVectorSet(0.f, 0.f, -1.f, 0.f), inverseView));
	const auto spawnPosition = cameraPosition + cameraForward * distance;

	TransformComponent transform{};
	XMStoreFloat3(&transform.translation, spawnPosition);

	return transform;
}

void EditorUI::BeginEntityRename(const entt::registry& registry, entt::entity entity)
{
	const auto* name = registry.try_get<NameComponent>(entity);

	renamingEntity = entity;
	entityRenameFocus = true;
	ImStrncpy(entityRenameBuffer, name ? name->name.c_str() : "", std::size(entityRenameBuffer));
}

void EditorUI::DrawAddComponentModal(entt::registry& registry)
{
	static constexpr const char* modalName = "Add Component";

	if (openAddComponentModal)
	{
		openAddComponentModal = false;
		newComponentStorage.reset();
		ImGui::OpenPopup(modalName);
	}

	ImGui::SetNextWindowSize({ 520.f, 340.f }, ImGuiCond_Appearing);

	if (!ImGui::BeginPopupModal(modalName, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings))
		return;

	// Can't add a component to no entity.
	if (!registry.valid(hierarchySelectedEntity))
	{
		newComponentStorage.reset();
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();

		return;
	}

	const entt::id_type newComponentType = newComponentStorage ? newComponentStorage.info().hash() : entt::id_type{ 0 };
	const auto selected = EntityReflection::componentMeta.find(newComponentType);

	// Header row: Cancel on the left, Add right aligned. Add stays disabled until a type is picked.
	const float rowStartX = ImGui::GetCursorPosX();
	const float rowWidth = ImGui::GetContentRegionAvail().x;

	const bool cancelPressed = ImGui::Button("Cancel");

	const char* addLabel = "Add";
	const float addWidth = ImGui::CalcTextSize(addLabel).x + ImGui::GetStyle().FramePadding.x * 2.f;
	ImGui::SameLine(rowStartX + rowWidth - addWidth);

	ImGui::BeginDisabled(selected == EntityReflection::componentMeta.end());
	const bool addPressed = ImGui::Button(addLabel);
	ImGui::EndDisabled();

	ImGui::Separator();

	// Component type list on the left, properties of the selected component on the right.
	const float listWidth = 180.f;
	const float bodyHeight = ImGui::GetContentRegionAvail().y;

	if (ImGui::BeginChild("ComponentTypeList", { listWidth, bodyHeight }, ImGuiChildFlags_Borders))
	{
		for (const auto& [id, component] : EntityReflection::componentMeta)
		{
			// Doesn't make sense to add internal components.
			if (component.internal)
				continue;

			// An entity can only hold one instance of a component type.
			const auto* storage = registry.storage(id);
			const bool alreadyPresent = storage && storage->contains(hierarchySelectedEntity);

			ImGui::BeginDisabled(alreadyPresent);

			if (ImGui::Selectable(component.name, id == newComponentType))
			{
				newComponentStorage = component.makeDefault();
			}

			ImGui::EndDisabled();

			if (alreadyPresent && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
			{
				ImGui::SetTooltip("Already attached to this entity.");
			}
		}
	}

	ImGui::EndChild();

	ImGui::SameLine();

	if (ImGui::BeginChild("ComponentProperties", { 0.f, bodyHeight }, ImGuiChildFlags_Borders))
	{
		if (selected != EntityReflection::componentMeta.end())
		{
			ImGui::PushID(selected->first);

			// Render without an owning entity, since this is just a preview.
			selected->second.render(newComponentStorage.data(), registry, entt::null);

			ImGui::PopID();
		}

		else
		{
			ImGui::TextDisabled("Select a component type.");
		}
	}

	ImGui::EndChild();

	if (addPressed && selected != EntityReflection::componentMeta.end())
	{
		selected->second.add(std::move(newComponentStorage), registry, hierarchySelectedEntity);
		newComponentStorage.reset();
		ImGui::CloseCurrentPopup();
	}

	else if (cancelPressed)
	{
		newComponentStorage.reset();
		ImGui::CloseCurrentPopup();
	}

	ImGui::EndPopup();
}

void EditorUI::DrawLayout()
{
	auto* viewport = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(viewport->WorkPos);
	ImGui::SetNextWindowSize(viewport->WorkSize);
	ImGui::SetNextWindowViewport(viewport->ID);

	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 0.f, 0.f });

	// Always draw the dock space.
	ImGui::Begin("Dock Space", nullptr,
		ImGuiWindowFlags_NoTitleBar |
		ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoResize |
		ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoBringToFrontOnFocus |
		ImGuiWindowFlags_NoNavFocus |
		ImGuiWindowFlags_MenuBar |
		ImGuiWindowFlags_NoDocking);

	ImGui::PopStyleVar(3);

	const auto dockSpaceId = ImGui::GetID("DockSpace");

	// Build the default dock layout if the user hasn't overriden it themselves.
	if (!ImGui::DockBuilderGetNode(dockSpaceId))
	{
		ImGui::DockBuilderRemoveNode(dockSpaceId);
		ImGui::DockBuilderAddNode(dockSpaceId, ImGuiDockNodeFlags_None);

		ImGuiID sceneDockId = 0;
		ImGuiID controlsDockId = 0;
		ImGuiID entitiesDockId = 0;
		ImGuiID propertiesDockId = 0;
		ImGuiID assetsDockId = 0;
		ImGuiID metricsDockId = 0;
		
		sceneDockId = ImGui::DockBuilderSplitNode(dockSpaceId, ImGuiDir_Left, 0.75f, nullptr, &controlsDockId);
		entitiesDockId = ImGui::DockBuilderSplitNode(controlsDockId, ImGuiDir_Up, 0.25f, nullptr, &propertiesDockId);
		controlsDockId = ImGui::DockBuilderSplitNode(entitiesDockId, ImGuiDir_Up, 0.4f, nullptr, &entitiesDockId);
		assetsDockId = ImGui::DockBuilderSplitNode(propertiesDockId, ImGuiDir_Up, 0.5f, nullptr, &propertiesDockId);
		propertiesDockId = ImGui::DockBuilderSplitNode(propertiesDockId, ImGuiDir_Up, 0.8f, nullptr, &metricsDockId);

		ImGui::DockBuilderDockWindow("Scene", sceneDockId);
		ImGui::DockBuilderDockWindow("Controls", controlsDockId);
		ImGui::DockBuilderDockWindow("Entity Hierarchy", entitiesDockId);
		ImGui::DockBuilderDockWindow("Property Viewer", propertiesDockId);
		ImGui::DockBuilderDockWindow("Metrics", metricsDockId);
		ImGui::DockBuilderDockWindow("Render Graph", propertiesDockId);
		ImGui::DockBuilderDockWindow("Sky Atmosphere", entitiesDockId);
		ImGui::DockBuilderDockWindow("Bloom", entitiesDockId);
		ImGui::DockBuilderDockWindow("Shadows", entitiesDockId);
		ImGui::DockBuilderDockWindow("Path Tracer", entitiesDockId);
		ImGui::DockBuilderDockWindow("Render Visualizer", propertiesDockId);
		ImGui::DockBuilderDockWindow("Scene Selector", assetsDockId);
		ImGui::DockBuilderDockWindow("Models", assetsDockId);
		ImGui::DockBuilderDockWindow("Dear ImGui Demo", sceneDockId);
		
		ImGui::DockBuilderFinish(dockSpaceId);
	}

	ImGui::DockSpace(dockSpaceId, { 0.f, 0.f });

	// Draw the menu in the dock space window.
	DrawMenu();

	ImGui::End();
}

void EditorUI::DrawDemoWindow()
{
	static bool demoWindowOpen = true;

	ImGui::ShowDemoWindow(&demoWindowOpen);
}

void EditorUI::DrawSelectionGizmo(entt::registry& registry)
{
	if (hierarchySelectedEntity == entt::null
		|| !registry.valid(hierarchySelectedEntity)
		|| !registry.all_of<TransformComponent>(hierarchySelectedEntity))
	{
		return;
	}

	// Hotkeys for switching gizmo operation/mode. Only honored when the scene window is focused
	// and a camera isn't being controlled.
	if (ImGui::IsWindowFocused() && registry.view<const ControlComponent>().size() == 0)
	{
		if (ImGui::IsKeyPressed(ImGuiKey_1))
			gizmoOperation = ImGuizmo::TRANSLATE;
		if (ImGui::IsKeyPressed(ImGuiKey_2))
			gizmoOperation = ImGuizmo::ROTATE;
		if (ImGui::IsKeyPressed(ImGuiKey_3))
			gizmoOperation = ImGuizmo::SCALE;
		if (ImGui::IsKeyPressed(ImGuiKey_X))
			gizmoMode = (gizmoMode == ImGuizmo::WORLD) ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
	}

	const auto& transform = registry.get<const TransformComponent>(hierarchySelectedEntity);
	const auto translation = XMVectorSet(transform.translation.x, transform.translation.y, transform.translation.z, 0.f);

	// Draw a debug bounding sphere around the selected entity whenever it has mesh geometry.
	// Placed before the behind-camera early-out so the sphere is always rendered while something
	// is selected, even if the entity drifts behind the camera (DebugShapes is world-space and
	// handled by the renderer, unlike the ImGuizmo overlay which has its own camera limits).
	if (registry.all_of<MeshComponent>(hierarchySelectedEntity))
	{
		const auto& mesh = registry.get<MeshComponent>(hierarchySelectedEntity);
		if (!mesh.subsets.empty())
		{
			const auto entityMatrix = BuildObjectWorldMatrix(transform);

			const auto mode = *CvarGet("editorMeshBoundsMode", int);
			if (mode == 1)
			{
				// Draw one sphere for the smallest enclosing bounds around all subsets.

				XMVECTOR minimum = XMVectorReplicate(std::numeric_limits<float>::max());
				XMVECTOR maximum = XMVectorReplicate(std::numeric_limits<float>::lowest());

				for (const auto& subset : mesh.subsets)
				{
					const auto worldMatrix = XMMatrixMultiply(XMLoadFloat4x4(&subset.transform), entityMatrix);
					const auto center = XMVector3Transform(XMLoadFloat3(&subset.boundingSphereCenter), worldMatrix);
					const auto radius = XMVectorReplicate(subset.boundingSphereRadius * MeshGeometry::MaxScaleAxis(worldMatrix));

					minimum = XMVectorMin(minimum, XMVectorSubtract(center, radius));
					maximum = XMVectorMax(maximum, XMVectorAdd(center, radius));
				}

				const auto center = XMVectorScale(XMVectorAdd(minimum, maximum), 0.5f);

				float radius = 0.f;
				for (const auto& subset : mesh.subsets)
				{
					const auto worldMatrix = XMMatrixMultiply(XMLoadFloat4x4(&subset.transform), entityMatrix);
					const auto subsetCenter = XMVector3Transform(XMLoadFloat3(&subset.boundingSphereCenter), worldMatrix);
					const float subsetRadius = subset.boundingSphereRadius * MeshGeometry::MaxScaleAxis(worldMatrix);
					const float distance = XMVectorGetX(XMVector3Length(XMVectorSubtract(subsetCenter, center)));

					radius = std::max(radius, distance + subsetRadius);
				}

				XMFLOAT3 centerStorage;
				XMStoreFloat3(&centerStorage, center);

				// Render without depth so the sphere is always visible.
				Draw::Sphere(centerStorage, radius, { 0.f, 1.f, 0.f, 1.f }, false);
			}
			else if (mode == 2)
			{
				// Draw one sphere for each subset

				for (const auto& subset : mesh.subsets)
				{
					const auto worldMatrix = XMMatrixMultiply(XMLoadFloat4x4(&subset.transform), entityMatrix);
					const auto center = XMVector3Transform(XMLoadFloat3(&subset.boundingSphereCenter), worldMatrix);
					const float subsetRadius = subset.boundingSphereRadius * MeshGeometry::MaxScaleAxis(worldMatrix);

					XMFLOAT3 centerStorage;
					XMStoreFloat3(&centerStorage, center);

					// Render without depth so the sphere is always visible.
					Draw::Sphere(centerStorage, subsetRadius, { 0.f, 1.f, 1.f, 1.f }, false);
				}
			}
		}
	}

	if (registry.all_of<ParticipatingMediaComponent>(hierarchySelectedEntity))
	{
		Draw::Cube(BuildObjectWorldMatrix(transform), { 1.f, 1.f, 1.f, 1.f });
	}

	if (const auto* light = registry.try_get<LightComponent>(hierarchySelectedEntity); light && light->type == LightType::Point)
	{
		// Render without depth so the range is always visible.
		Draw::Sphere(transform.translation, light->ComputeRadius(*CvarGet("lightCutoff", float)), { 1.f, 1.f, 1.f, 1.f }, false);
		if (light->sourceRadius > 0.f)
		{
			Draw::Sphere(transform.translation, light->sourceRadius, { 1.f, 1.f, 0.f, 1.f }, false);
		}
	}

	// Behind-camera early-out. ImGuizmo has its own check, but it doesn't work with reverse Z.
	// Do the test in view space, where the projection quirk doesn't apply: in RH view space,
	// in-front points have z < 0. Allow an in-progress drag to keep updating even if the entity
	// briefly crosses behind the camera. Also check for "too close" to the camera, so the gizmo
	// doesn't bug out.
	const XMVECTOR worldPos = XMVectorSetW(translation, 1.f);
	const XMVECTOR viewPos = XMVector4Transform(worldPos, globalViewMatrix);
	const float eyeDistance = XMVectorGetX(XMVector3Length(viewPos));
	if ((XMVectorGetZ(viewPos) >= 0.f || eyeDistance < 0.1f) && !ImGuizmo::IsUsing())
	{
		return;
	}

	ImGuizmo::SetDrawlist();
	ImGuizmo::SetOrthographic(false);

	const float visibleWidth = sceneViewportMax.x - sceneViewportMin.x;
	const float visibleHeight = sceneViewportMax.y - sceneViewportMin.y;
	ImGuizmo::SetRect(sceneViewportMin.x, sceneViewportMin.y, visibleWidth, visibleHeight);

	const auto scaling = XMVectorSet(transform.scale.x, transform.scale.y, transform.scale.z, 0.f);
	const auto scalingMat = XMMatrixScalingFromVector(scaling);
	const auto rotationMat = XMMatrixRotationX(-transform.rotation.x) * XMMatrixRotationY(-transform.rotation.y) * XMMatrixRotationZ(-transform.rotation.z);
	const auto translationMat = XMMatrixTranslationFromVector(translation);

	XMFLOAT4X4 model;
	XMStoreFloat4x4(&model, scalingMat * rotationMat * translationMat);

	// The scene image is a UV-cropped view of a render target that may be larger than the visible
	// window: the renderer projects to the FULL render target's NDC range, but the user only sees
	// the central [sceneWidthUV, 1 - sceneWidthUV] slice. Since SetRect is locked to the visible
	// rect (so the hard clip above doesn't escape the scene window), we instead compose a scale
	// onto the projection that "zooms" the visible NDC slice to fill [-1, 1]. The math:
	//   visible NDC range = [-1 + 2*uv, 1 - 2*uv] → width 2*(1 - 2*uv).
	//   To map that to [-1, 1] (full NDC for ImGuizmo's SetRect), scale by 1/(1 - 2*uv).
	// This produces the same screen position the renderer does, and works the same for ImGuizmo's
	// inverse-projection mouse picking on gizmo handles.
	const float zoomX = 1.f / std::max(1.f - 2.f * sceneWidthUV, 1e-4f);
	const float zoomY = 1.f / std::max(1.f - 2.f * sceneHeightUV, 1e-4f);
	const auto cropScale = XMMatrixScaling(zoomX, zoomY, 1.f);

	XMFLOAT4X4 view, projection;
	XMStoreFloat4x4(&view, globalViewMatrix);
	XMStoreFloat4x4(&projection, globalProjectionMatrix * cropScale);

	// ImGuizmo unprojects points on the far plane, which isn't possible when it's infinitely far away. Give it an equivalent
	// projection with a finite far plane instead. This only affects depth, so the gizmo still lines up with the scene.
	// The planes scale with the distance to the entity, otherwise ImGuizmo hides the gizmo as it approaches the far plane.
	const float gizmoDistance = std::max(eyeDistance, 0.1f);
	const float gizmoNearPlane = gizmoDistance * 0.1f;
	const float gizmoFarPlane = gizmoDistance * 10.f;
	projection._33 = gizmoNearPlane / (gizmoFarPlane - gizmoNearPlane);
	projection._43 = gizmoFarPlane * projection._33;

	const auto op = static_cast<ImGuizmo::OPERATION>(gizmoOperation);
	const auto mode = static_cast<ImGuizmo::MODE>(gizmoMode);

	if (ImGuizmo::Manipulate(&view.m[0][0], &projection.m[0][0], op, mode, &model.m[0][0]))
	{
		float t[3], r[3], s[3];
		ImGuizmo::DecomposeMatrixToComponents(&model.m[0][0], t, r, s);

		registry.patch<TransformComponent>(hierarchySelectedEntity, [&](TransformComponent& updated)
		{
			updated.translation = { t[0], t[1], t[2] };
			updated.rotation = {
				-XMConvertToRadians(r[0]),
				-XMConvertToRadians(r[1]),
				-XMConvertToRadians(r[2]),
			};
			updated.scale = { s[0], s[1], s[2] };
		});
	}
}

void EditorUI::DrawSceneToolbar(const ImVec2& viewportMin, const ImVec2& viewportMax)
{
	const float buttonSize = 28.f;
	const float buttonSpacing = 4.f;     // Spacing between adjacent buttons in the same group.
	const float groupSpacing = 10.f;     // Wider gap between the view buttons and the gizmo cluster.
	const float padding = 12.f;          // Distance from the scene viewport edges.
	const float fadedOpacity = 0.25f;    // Baseline opacity when the cursor is far away.
	const float proximityRadius = 80.f;  // Distance at which the toolbar starts to fade in.

	// Path tracer and grid buttons + 3 gizmo mode buttons.
	const float toolbarWidth = buttonSize * 5.f + buttonSpacing * 3.f + groupSpacing;
	const float toolbarHeight = buttonSize;

	const ImVec2 toolbarPos = {
		viewportMax.x - toolbarWidth - padding,
		viewportMin.y + padding,
	};
	const ImVec2 toolbarRectMax = toolbarPos + ImVec2{ toolbarWidth, toolbarHeight };

	// Track the toolbar bounds so other code can use it, like Picking.
	sceneToolbarMin = toolbarPos;
	sceneToolbarMax = toolbarRectMax;

	// Drive the fade from the cursor's distance to the toolbar rect. If the cursor is inside
	// the rect the distance is zero. Outside, we use the closest-point distance and fade in as
	// it approaches the edge so the buttons "wake up" before the cursor reaches them.
	const ImVec2 mouse = ImGui::GetIO().MousePos;
	const float dx = std::max({ toolbarPos.x - mouse.x, 0.f, mouse.x - toolbarRectMax.x });
	const float dy = std::max({ toolbarPos.y - mouse.y, 0.f, mouse.y - toolbarRectMax.y });
	const float distance = std::sqrt(dx * dx + dy * dy);
	const float proximity = std::clamp(1.f - distance / proximityRadius, 0.f, 1.f);
	const float targetOpacity = std::lerp(fadedOpacity, 1.f, proximity);

	// Exponential smoothing toward the target so the fade animates rather than snaps.
	const float dt = std::max(ImGui::GetIO().DeltaTime, 0.f);
	const float smoothingRate = 14.f;
	const float blend = 1.f - std::exp(-dt * smoothingRate);
	sceneToolbarOpacity = std::lerp(sceneToolbarOpacity, targetOpacity, blend);

	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { buttonSpacing, 0.f });

	// SetCursorPos expects window-local coordinates. The scene window does not scroll, so
	// converting the screen-space toolbar position with GetWindowPos is sufficient.
	ImGui::SetCursorPos(ImVec2{ toolbarPos.x - ImGui::GetWindowPos().x, toolbarPos.y - ImGui::GetWindowPos().y });
	const bool pathTracerSupported = Renderer::Get().pathTracer.IsSupported();
	const bool pathTracerEnabled = Renderer::Get().pathTracer.IsEnabled();
	const char* pathTracerTooltip = pathTracerSupported ? "Toggle path traced reference" : "Path tracing unsupported";
	if (ImGui::FloatingIconButton((char*)ICON_FA_COLUMNS, pathTracerTooltip, pathTracerEnabled, sceneToolbarOpacity, { buttonSize, buttonSize }) && pathTracerSupported)
	{
		CvarSet("pathTracerEnabled", pathTracerEnabled ? 0 : 1);
	}

	ImGui::SameLine(0.f, buttonSpacing);
	bool gridEnabled = *CvarGet("referenceGridEnabled", int) != 0;
	if (ImGui::FloatingIconButton((char*)ICON_FA_BORDER_ALL, "Toggle reference grid", gridEnabled, sceneToolbarOpacity, { buttonSize, buttonSize }))
	{
		CvarSet("referenceGridEnabled", gridEnabled ? 0 : 1);
	}

	ImGui::SameLine(0.f, groupSpacing);
	if (ImGui::FloatingIconButton((char*)ICON_FA_ARROWS_ALT, "Translate (1)", gizmoOperation == ImGuizmo::TRANSLATE, sceneToolbarOpacity, { buttonSize, buttonSize }))
	{
		gizmoOperation = ImGuizmo::TRANSLATE;
	}
	ImGui::SameLine(0.f, buttonSpacing);
	if (ImGui::FloatingIconButton((char*)ICON_FA_SYNC_ALT, "Rotate (2)", gizmoOperation == ImGuizmo::ROTATE, sceneToolbarOpacity, { buttonSize, buttonSize }))
	{
		gizmoOperation = ImGuizmo::ROTATE;
	}
	ImGui::SameLine(0.f, buttonSpacing);
	if (ImGui::FloatingIconButton((char*)ICON_FA_EXPAND_ALT, "Scale (3)", gizmoOperation == ImGuizmo::SCALE, sceneToolbarOpacity, { buttonSize, buttonSize }))
	{
		gizmoOperation = ImGuizmo::SCALE;
	}

	ImGui::PopStyleVar();
}

void EditorUI::DrawPathTracerDivider(const PathTracer& pathTracer, const ImVec2& viewportMin, const ImVec2& viewportMax, bool interactive)
{
	pathTracerDividerHovered = false;

	if (!pathTracer.IsEnabled())
		return;

	const float handleWidth = 14.f;
	const float handleHeight = 40.f;
	const float snapDistance = 12.f;  // Makes it easy to get rid of one of the images entirely.
	const float width = viewportMax.x - viewportMin.x;

	// The split is relative to the whole image, but the window only shows the middle of it.
	const float visibleUV = std::max(1.f - 2.f * sceneWidthUV, 1e-4f);
	float position = std::clamp((*CvarGet("pathTracerSplit", float) - sceneWidthUV) / visibleUV, 0.f, 1.f) * width;

	// The whole height can be dragged. Keep it inside of the window at the edges, so that it can always be brought back.
	const auto getHandleCenter = [&]() { return viewportMin.x + std::clamp(position, handleWidth * 0.5f, std::max(width - handleWidth * 0.5f, handleWidth * 0.5f)); };

	// Give the gizmo priority, but don't let go of the divider when it's dragged across the gizmo.
	const bool wasActive = ImGui::GetActiveID() == ImGui::GetID("##PathTracerDivider");
	if (interactive && (wasActive || (!ImGuizmo::IsOver() && !ImGuizmo::IsUsing())))
	{
		ImGui::SetCursorScreenPos({ getHandleCenter() - handleWidth * 0.5f, viewportMin.y });
		ImGui::InvisibleButton("##PathTracerDivider", { handleWidth, viewportMax.y - viewportMin.y });
		pathTracerDividerHovered = ImGui::IsItemHovered() || ImGui::IsItemActive();

		if (pathTracerDividerHovered)
		{
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
		}

		if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.f))
		{
			position = ImGui::GetMousePos().x - viewportMin.x;
			float split = sceneWidthUV + position / width * visibleUV;
			if (position < snapDistance)
			{
				position = 0.f;
				split = 0.f;
			}
			else if (position > width - snapDistance)
			{
				position = width;
				split = 1.f;
			}
			CvarSet("pathTracerSplit", split);
		}
	}

	auto* drawList = ImGui::GetWindowDrawList();
	const float line = viewportMin.x + position;
	const auto color = IM_COL32(255, 255, 255, pathTracerDividerHovered ? 255 : 160);
	drawList->AddLine({ line, viewportMin.y }, { line, viewportMax.y }, color, pathTracerDividerHovered ? 2.f : 1.f);

	// Only show the handle while the cursor is in the scene, or if it's being dragged out of it.
	const bool cursorInScene = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
		ImGui::IsMouseHoveringRect(viewportMin, viewportMax);
	if (interactive && (cursorInScene || pathTracerDividerHovered))
	{
		const ImVec2 center{ getHandleCenter(), (viewportMin.y + viewportMax.y) * 0.5f };
		const ImVec2 extent{ handleWidth * 0.5f, handleHeight * 0.5f };
		drawList->AddRectFilled(center - extent, center + extent, color, 4.f);
		for (const float offset : { -2.f, 2.f })
		{
			drawList->AddLine({ center.x + offset, center.y - 8.f }, { center.x + offset, center.y + 8.f }, IM_COL32(40, 40, 40, 255));
		}
	}
}

void EditorUI::UpdateVideoMemory(const RenderDevice& device)
{
	videoMemory = device.QueryVideoMemory();

	// Compare against the budget instead of the capacity, since paging starts as soon as we go over budget.
	const bool overBudget = videoMemory.usage > videoMemory.budget;
	if (overBudget == videoMemoryWarning)
	{
		videoMemoryWarningTimer = 0.f;
		return;
	}

	// The budget can briefly drop, so only change the warning if this lasts. Clamp the delta so that a single long
	// frame, such as one loading a model, isn't enough.
	videoMemoryWarningTimer += std::min(ImGui::GetIO().DeltaTime, 0.1f);
	if (videoMemoryWarningTimer >= 1.f)
	{
		videoMemoryWarning = overBudget;
		videoMemoryWarningTimer = 0.f;
	}
}

void EditorUI::DrawVideoMemoryWarning(const ImVec2& viewportMin, const ImVec2& viewportMax)
{
	if (!videoMemoryWarning)
		return;

	const float padding = 12.f;  // Matches the scene toolbar's viewport inset.

	// The console covers the top of the scene, so sit beneath it.
	float top = viewportMin.y + padding;
	if (consoleOpen)
	{
		top += std::min(viewportMax.y - viewportMin.y, consoleHistoryHeight) + consoleInputHeight;
	}

	constexpr auto gigabyte = 1024.f * 1024.f * 1024.f;

	ImGui::SetCursorPos({ viewportMin.x + padding, top });
	ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 64, 64, 255));
	ImGui::Text("VRAM over budget: %.1f / %.1f GB", videoMemory.usage / gigabyte, videoMemory.budget / gigabyte);
	ImGui::PopStyleColor();
}

void EditorUI::DrawMaterialLoadingBanner(const ImVec2& viewportMin, const ImVec2& viewportMax)
{
	// Display how many materials are pending load, if any.
	const auto* factory = Renderer::Get().materialFactory.get();
	if (!factory)
		return;

	const size_t pending = factory->GetPendingCount();
	if (pending == 0)
		return;

	const float padding = 12.f;  // Matches the scene toolbar's viewport inset.
	const float toolbarHeight = 28.f;
	const float spacing = 8.f;

	// Sit directly beneath the floating toolbar, dropping below the FPS readout when it's visible
	// so the two don't overlap.
	float top = viewportMin.y + padding + toolbarHeight + spacing;
	if (showFps && frameTimes.size() > 0)
	{
		top += ImGui::GetTextLineHeight() * 1.5f + spacing;
	}

	const auto text = std::to_string(pending) + (pending == 1 ? " material loading..." : " materials loading...");
	const auto textSize = ImGui::CalcTextSize(text.c_str());
	const ImVec2 textPosition{ viewportMax.x - textSize.x - padding, top };

	ImGui::SetCursorPos(textPosition);
	ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(255, 64, 64, 255));
	ImGui::TextUnformatted(text.c_str());
	ImGui::PopStyleColor();
}

void EditorUI::DrawSceneIcon(RenderDevice* device, entt::registry& registry, const SceneMetadata& scene)
{
	// Card geometry. The thumbnail occupies the upper square region, the name is rendered below
	// it, and the whole rect is a single click target so the user can target either the image
	// or the label.
	constexpr float thumbnailSize = 96.f;
	constexpr float padding = 6.f;
	const float textHeight = ImGui::GetTextLineHeight();
	const ImVec2 cardSize{ thumbnailSize + padding * 2.f, thumbnailSize + textHeight + padding * 3.f };

	ImGui::PushID(scene.path.generic_string().c_str());

	const ImVec2 cardMin = ImGui::GetCursorScreenPos();
	const bool clicked = ImGui::InvisibleButton("##scene_card", cardSize);
	const bool hovered = ImGui::IsItemHovered();
	const bool held = ImGui::IsItemActive();
	const ImVec2 cardMax = cardMin + cardSize;

	// Right-click context menu. All filesystem work is deferred.
	if (ImGui::BeginPopupContextItem("##scene_card_context"))
	{
		if (ImGui::MenuItem("Rename"))
		{
			renamingScenePath = scene.path;
			const auto stem = scene.path.stem().string();
			const auto copyLen = std::min(stem.size(), sizeof(renameBuffer) - 1);
			std::memcpy(renameBuffer, stem.data(), copyLen);
			renameBuffer[copyLen] = '\0';
		}
		if (ImGui::MenuItem("Delete"))
		{
			pendingDeletePath = scene.path;
		}
		ImGui::EndPopup();
	}

	auto* drawList = ImGui::GetWindowDrawList();
	const auto& style = ImGui::GetStyle();
	const float rounding = style.FrameRounding;

	// Card background reacts to hover/press so the user gets standard button feedback even
	// though the contents are drawn directly to the draw list.
	const ImU32 backgroundColor = ImGui::GetColorU32(
		held ? ImGuiCol_ButtonActive : (hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button));
	drawList->AddRectFilled(cardMin, cardMax, backgroundColor, rounding);
	drawList->AddRect(cardMin, cardMax, ImGui::GetColorU32(ImGuiCol_Border), rounding, 0, 1.f);

	// Thumbnail region — image when a valid texture is available, otherwise a sunken panel
	// with a centered placeholder label.
	const ImVec2 thumbMin = cardMin + ImVec2{ padding, padding };
	const ImVec2 thumbMax = thumbMin + ImVec2{ thumbnailSize, thumbnailSize };

	if (device && device->GetResourceManager().Valid(scene.thumbnail))
	{
		const auto& textureComponent = device->GetResourceManager().Get(scene.thumbnail);
		drawList->AddImageRounded(
			(ImTextureID)textureComponent.SRV->bindlessIndex,
			thumbMin, thumbMax,
			{ 0.f, 0.f }, { 1.f, 1.f },
			IM_COL32_WHITE,
			rounding);
	}

	else
	{
		drawList->AddRectFilled(thumbMin, thumbMax, ImGui::GetColorU32(ImGuiCol_FrameBg), rounding);

		const char* placeholder = "No Thumbnail";
		const ImVec2 placeholderSize = ImGui::CalcTextSize(placeholder);
		const ImVec2 placeholderPos{
			thumbMin.x + (thumbnailSize - placeholderSize.x) * 0.5f,
			thumbMin.y + (thumbnailSize - placeholderSize.y) * 0.5f
		};
		drawList->AddText(placeholderPos, ImGui::GetColorU32(ImGuiCol_TextDisabled), placeholder);
	}

	// Centered, hard-clipped name strip directly under the thumbnail. Clipping prevents long
	// scene names from spilling outside the card footprint.
	const ImVec2 nameSize = ImGui::CalcTextSize(scene.name.c_str());
	const ImVec2 nameClipMin{ thumbMin.x, thumbMax.y + padding };
	const ImVec2 nameClipMax{ thumbMax.x, nameClipMin.y + textHeight };
	const ImVec2 namePos{
		thumbMin.x + std::max(0.f, (thumbnailSize - nameSize.x) * 0.5f),
		nameClipMin.y
	};
	drawList->PushClipRect(nameClipMin, nameClipMax, true);
	drawList->AddText(namePos, ImGui::GetColorU32(ImGuiCol_Text), scene.name.c_str());
	drawList->PopClipRect();

	// Tooltip shows the full scene path on hover.
	if (hovered)
	{
		ImGui::SetTooltip("%s", scene.path.generic_string().c_str());
	}

	if (clicked)
	{
		Scene::Load(registry, scene.path);
	}

	ImGui::PopID();
}

void EditorUI::DrawScene(RenderDevice* device, entt::registry& registry, TextureHandle sceneTexture)
{
	const auto& sceneDescription = device->GetResourceManager().Get(sceneTexture).description;

	ImGui::SetNextWindowSizeConstraints({ 100.f, 100.f }, { (float)sceneDescription.width, (float)sceneDescription.height });

	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 0.f, 0.f });  // Remove window padding.

	if (ImGui::Begin("Scene", nullptr, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse))
	{
		const auto viewportMin = ImGui::GetWindowContentRegionMin();
		const auto viewportMax = ImGui::GetWindowContentRegionMax();
		const auto viewportSize = viewportMax - viewportMin;
		const auto widthUV = (1.f - (viewportSize.x / sceneDescription.width)) * 0.5f;
		const auto heightUV = (1.f - (viewportSize.y / sceneDescription.height)) * 0.5f;

		sceneWidthUV = widthUV;
		sceneHeightUV = heightUV;
		sceneViewportMin = ImGui::GetWindowPos() + ImGui::GetWindowContentRegionMin();
		sceneViewportMax = ImGui::GetWindowPos() + ImGui::GetWindowContentRegionMax();

		ImGui::Image(device, sceneTexture, { 1.f, 1.f }, { widthUV, heightUV }, { 1.f + widthUV, 1.f + heightUV });

		// Draw the manipulation gizmo before click handling to account for gizmo hover.
		DrawSelectionGizmo(registry);

		// Only draw the toolbar if not in control.
		const bool inControl = registry.view<const ControlComponent>().size() > 0;
		if (!inControl)
		{
			DrawSceneToolbar(sceneViewportMin, sceneViewportMax);
		}

		DrawPathTracerDivider(Renderer::Get().pathTracer, sceneViewportMin, sceneViewportMax, !inControl);

		// Double clicking the viewport grants control.
		const bool shouldReacquireControl = consoleClosedThisFrame && consoleInputFocus;
		if ((ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && ImGui::IsWindowHovered(ImGuiHoveredFlags_None) && !pathTracerDividerHovered) || shouldReacquireControl)
		{
			// #TODO: Grant control to only the camera that the viewport is linked to, not every camera-owning entity.
			registry.view<const CameraComponent>().each([&](auto entity, const auto&)
			{
				if (!registry.all_of<ControlComponent>(entity))
				{
					registry.emplace<ControlComponent>(entity);
				}
			});
		}

		// Single click tries to select an entity in the scene.
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
			!ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
			ImGui::IsWindowHovered(ImGuiHoveredFlags_None) &&
			!ImGuizmo::IsOver() &&
			!ImGuizmo::IsUsing() &&
			!ImGui::IsMouseHoveringRect(sceneToolbarMin, sceneToolbarMax, false) &&
			!pathTracerDividerHovered &&
			registry.view<const ControlComponent>().size() == 0)
		{
			const ImVec2 mouseLocal = ImGui::GetMousePos() - sceneViewportMin;
			const ImVec2 viewportPixels = sceneViewportMax - sceneViewportMin;

			XMVECTOR rayOrigin, rayDirection;
			Picking::ProjectUIToWorld(mouseLocal.x, mouseLocal.y, viewportPixels.x, viewportPixels.y, sceneWidthUV, sceneHeightUV,
				globalViewMatrix, globalProjectionMatrix, rayOrigin, rayDirection);
			const entt::entity picked = Picking::Pick(registry, rayOrigin, rayDirection);

			// Scroll the hierarchy to the entity we just picked.
			if (registry.valid(picked) && picked != hierarchySelectedEntity)
				scrollToSelectedEntity = true;

			hierarchySelectedEntity = picked;
		}

		// Use a dummy object to get proper drag drop bounds.
		const float padding = 4.f;
		ImGui::SetCursorPos(ImGui::GetWindowContentRegionMin() + ImVec2{ padding, padding });
		ImGui::Dummy(ImGui::GetWindowContentRegionMax() - ImGui::GetWindowContentRegionMin() - ImVec2{ padding * 2.f, padding * 2.f });

		if (ImGui::BeginDragDropTarget())
		{
			if (const auto* payload = ImGui::AcceptDragDropPayload("RenderOverlay", ImGuiDragDropFlags_None))
			{
				renderOverlayOnScene = true;
			}

			if (const auto* payload = ImGui::AcceptDragDropPayload("ModelBrowserItem", ImGuiDragDropFlags_None))
			{
				const std::filesystem::path modelPath{ static_cast<const char*>(payload->Data) };
				hierarchySelectedEntity = CreateAssetEntity(registry, modelPath);
				scrollToSelectedEntity = true;
			}

			ImGui::EndDragDropTarget();
		}

		ImGui::SetCursorPos(viewportMin);
		DrawRenderOverlayProxy(device, sceneViewportMin, sceneViewportMax);

		if (showFps && frameTimes.size() > 0)
		{
			auto& style = ImGui::GetStyle();

			ImGui::SetWindowFontScale(1.5f);

			const auto fpsTextSize = ImGui::CalcTextSize("FPS: 000.0");
			const auto fpsTextPosition = ImVec2{ viewportMax.x - fpsTextSize.x - 40.f, viewportMin.y + 40.f };
			ImGui::SetCursorPos(fpsTextPosition);

			const auto border = 2.f;
			const auto offset = 2.f;
			const auto screenOffset = ImGui::GetWindowPos();
			const auto frameMin = ImVec2{ fpsTextPosition.x - border - 4.f, fpsTextPosition.y - border - offset };
			const auto frameMax = ImVec2{ fpsTextPosition.x + fpsTextSize.x + border + 4.f, fpsTextPosition.y + fpsTextSize.y + border - offset };
			auto frameColor = ImGui::GetColorU32(ImGuiCol_FrameBg, 0.85f);
			ImGui::RenderFrame(screenOffset + frameMin, screenOffset + frameMax, frameColor, true);

			const auto fps = 1000000.f / frameTimes.back();
			auto textColor = IM_COL32(0, 255, 0, 255);
			if (fps < 30.f)
				textColor = IM_COL32(255, 0, 0, 255);
			else if (fps < 60.f)
				textColor = IM_COL32(252, 86, 3, 255);
			ImGui::PushStyleColor(ImGuiCol_Text, textColor);
			ImGui::Text("FPS: %.1f", fps);
			ImGui::PopStyleColor();
			ImGui::SetWindowFontScale(1.f);
		}

		DrawMaterialLoadingBanner(viewportMin, viewportMax);
		DrawVideoMemoryWarning(viewportMin, viewportMax);

		ImGui::SetCursorPos(viewportMin);
		DrawConsole(registry, sceneViewportMin, sceneViewportMax);
	}

	ImGui::End();

	ImGui::PopStyleVar();
}

void EditorUI::DrawSceneSelector(RenderDevice* device, entt::registry& registry)
{
	if (!sceneSelectorOpen)
	{
		return;
	}

	// Handle scene refresh inside the render pass since thumbnail uploading might happen.
	if (refreshScenes)
	{
		refreshScenes = false;
		loadedScenes = Scene::List(*device);
	}

	if (ImGui::Begin("Scene Selector", &sceneSelectorOpen))
	{
		if (ImGui::Button("Clear scene"))
		{
			Scene::Clear(registry);

			// Restore a simple spectator camera.
			TransformComponent spectatorTransform{};
			spectatorTransform.translation = { 0.f, 0.f, 100.f };
			spectatorTransform.rotation = { 0.f, 0.f, 0.f };

			const auto spectator = registry.create();
			registry.emplace<NameComponent>(spectator, "Spectator");
			registry.emplace<TransformComponent>(spectator, std::move(spectatorTransform));
			registry.emplace<CameraComponent>(spectator);
		}

		ImGui::SameLine();
		if (ImGui::Button("Save scene"))
		{
			pendingSavePath = PickNextNewScenePath();
			pendingSaveCaptureEnqueued = false;
		}

		ImGui::SameLine();
		ImGui::PushID("refresh_scenes");
		if (ImGui::Button((char*)ICON_FA_SYNC))
		{
			RefreshScenes(*device);
		}
		if (ImGui::IsItemHovered())
		{
			ImGui::SetTooltip("Reload scenes");
		}
		ImGui::PopID();

		ImGui::Separator();

		if (loadedScenes.size() == 0)
		{
			ImGui::TextDisabled("No scenes found.");
		}
		else
		{
			// Keep the card width here in sync with the geometry used by DrawSceneIcon so the
			// wrapping math lines up with what is actually rendered.
			constexpr float thumbnailSize = 96.f;
			constexpr float padding = 6.f;
			const float cardWidth = thumbnailSize + padding * 2.f;

			const float available = ImGui::GetContentRegionAvail().x;
			const float spacing = ImGui::GetStyle().ItemSpacing.x;
			const int columns = std::max(1, static_cast<int>((available + spacing) / (cardWidth + spacing)));

			int column = 0;
			for (const auto& scene : loadedScenes)
			{
				if (column != 0)
				{
					ImGui::SameLine();
				}

				DrawSceneIcon(device, registry, scene);

				if (++column >= columns)
				{
					column = 0;
				}
			}
		}
	}

	ImGui::End();

	// Handle scene mutations after the draw loop is complete.
	if (pendingDeletePath.has_value())
	{
		std::error_code ec;
		std::filesystem::remove(*pendingDeletePath, ec);
		if (ec)
		{
			VGLogWarning(logEditor, "Failed to delete scene '{}': {}",
				pendingDeletePath->generic_wstring(), Str2WideStr(ec.message()));
		}
		pendingDeletePath.reset();
		if (device)
		{
			RefreshScenes(*device);
		}
	}

	if (renamingScenePath.has_value())
	{
		if (!ImGui::IsPopupOpen("Rename Scene"))
		{
			ImGui::OpenPopup("Rename Scene");
		}
	}
	if (ImGui::BeginPopupModal("Rename Scene", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
	{
		ImGui::Text("New name (no extension):");
		if (ImGui::IsWindowAppearing())
		{
			ImGui::SetKeyboardFocusHere();
		}
		const bool committed = ImGui::InputText("##rename_scene_input", renameBuffer, sizeof(renameBuffer),
			ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);

		const bool okPressed = ImGui::Button("OK") || committed;
		ImGui::SameLine();
		const bool cancelPressed = ImGui::Button("Cancel");

		if (okPressed && renamingScenePath.has_value())
		{
			const std::string newStem = renameBuffer;
			if (!newStem.empty())
			{
				const auto newPath = renamingScenePath->parent_path() / (newStem + ".scene");
				std::error_code ec;
				std::filesystem::rename(*renamingScenePath, newPath, ec);
				if (ec)
				{
					VGLogWarning(logEditor, "Failed to rename scene '{}' to '{}': {}",
						renamingScenePath->generic_wstring(), newPath.generic_wstring(),
						Str2WideStr(ec.message()));
				}
			}
			renamingScenePath.reset();
			ImGui::CloseCurrentPopup();
			if (device)
			{
				RefreshScenes(*device);
			}
		}
		else if (cancelPressed)
		{
			renamingScenePath.reset();
			ImGui::CloseCurrentPopup();
		}

		ImGui::EndPopup();
	}
}

void EditorUI::ScanModels()
{
	models.clear();

	// Everything that AssetLoader supports.
	for (const auto* directory : { "../Assets/Models", "../Assets/Volumetrics" })
	{
		const auto root = Config::shadersPath / directory;
		if (!std::filesystem::exists(root))
		{
			continue;
		}

		for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
		{
			if (!entry.is_regular_file())
			{
				continue;
			}

			auto extension = entry.path().extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return std::tolower(c); });

			const bool volume = AssetLoader::IsVolume(entry.path());
			if (volume || extension == ".gltf" || extension == ".glb")
			{
				models.push_back({ entry.path().stem().string(), entry.path(), volume });
			}
		}
	}

	std::sort(models.begin(), models.end(), [](const auto& lhs, const auto& rhs) { return lhs.name < rhs.name; });
}

void EditorUI::DrawModelTile(const ModelEntry& model)
{
	const float tileYScale = 0.15f;
	const float textHeight = ImGui::GetTextLineHeight();
	const ImVec2 cardSize{ modelTileSize + modelTilePadding * 2.f, modelTileSize * tileYScale + textHeight + modelTilePadding * 3.f };

	const auto* icon = (char*)(model.volume ? ICON_FA_SMOG : ICON_FA_CUBE);

	ImGui::PushID(model.path.generic_string().c_str());

	const ImVec2 cardMin = ImGui::GetCursorScreenPos();
	ImGui::InvisibleButton("##model_card", cardSize);
	const bool hovered = ImGui::IsItemHovered();
	const bool held = ImGui::IsItemActive();
	const ImVec2 cardMax = cardMin + cardSize;

	// The drag source must be tied to the invisible button item above.
	if (ImGui::BeginDragDropSource())
	{
		const std::string pathStr = model.path.generic_string();
		ImGui::SetDragDropPayload("ModelBrowserItem", pathStr.c_str(), pathStr.size() + 1);
		ImGui::Text("%s %s", icon, model.name.c_str());
		ImGui::EndDragDropSource();
	}

	auto* drawList = ImGui::GetWindowDrawList();
	const auto& style = ImGui::GetStyle();
	const float rounding = style.FrameRounding;

	const ImU32 backgroundColor = ImGui::GetColorU32(
		held ? ImGuiCol_ButtonActive : (hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button));
	drawList->AddRectFilled(cardMin, cardMax, backgroundColor, rounding);
	drawList->AddRect(cardMin, cardMax, ImGui::GetColorU32(ImGuiCol_Border), rounding, 0, 1.f);

	const ImVec2 iconMin = cardMin + ImVec2{ modelTilePadding, modelTilePadding };
	const ImVec2 iconSize = ImGui::CalcTextSize(icon);
	const ImVec2 iconPos{
		iconMin.x + (modelTileSize - iconSize.x) * 0.5f,
		iconMin.y + (modelTileSize * tileYScale - iconSize.y) * 0.5f
	};
	drawList->AddText(iconPos, ImGui::GetColorU32(ImGuiCol_Text), icon);

	// Clip the text and center under the tile icon.
	const ImVec2 nameSize = ImGui::CalcTextSize(model.name.c_str());
	const ImVec2 nameClipMin{ iconMin.x, iconMin.y + modelTileSize * tileYScale + modelTilePadding };
	const ImVec2 nameClipMax{ iconMin.x + modelTileSize, nameClipMin.y + textHeight };
	const ImVec2 namePos{
		iconMin.x + std::max(0.f, (modelTileSize - nameSize.x) * 0.5f),
		nameClipMin.y
	};
	drawList->PushClipRect(nameClipMin, nameClipMax, true);
	drawList->AddText(namePos, ImGui::GetColorU32(ImGuiCol_Text), model.name.c_str());
	drawList->PopClipRect();

	if (hovered)
	{
		ImGui::SetTooltip("%s", std::filesystem::weakly_canonical(model.path).generic_string().c_str());
	}

	ImGui::PopID();
}

entt::entity EditorUI::CreateAssetEntity(entt::registry& registry, const std::filesystem::path& assetPath)
{
	// Create with basic components.
	const auto entity = registry.create();
	registry.emplace<NameComponent>(entity, assetPath.stem().string());
	auto& transform = registry.emplace<TransformComponent>(entity, ComputeSpawnTransform());
	registry.emplace<AssetComponent>(entity, assetPath);
	AssetManager::Get().ResolveAsset(registry, entity);

	if (const auto* component = registry.try_get<SparseVolumeComponent>(entity); component && component->volume)
	{
		// Volumes can be very large, so make sure that the camera isn't inside of it.
		const auto size = component->volume->GetDefaultSize();
		const float radius = 0.5f * XMVectorGetX(XMVector3Length(XMLoadFloat3(&size)));
		transform = ComputeSpawnTransform(10.f + radius);
		transform.scale = size;
		transform.rotation.x = -XM_PIDIV2;  // Most programs that export volumes are Y up.
	}

	return entity;
}

void EditorUI::DrawModelBrowser()
{
	if (!modelBrowserOpen)
	{
		return;
	}

	if (refreshModels)
	{
		ScanModels();
		refreshModels = false;
	}

	if (ImGui::Begin("Models", &modelBrowserOpen))
	{
		if (ImGui::Button((char*)ICON_FA_SYNC " Refresh"))
		{
			refreshModels = true;
		}

		ImGui::Separator();

		if (models.empty())
		{
			ImGui::TextDisabled("No models found in Assets/Models or Assets/Volumetrics.");
		}
		else
		{
			const float cardWidth = modelTileSize + modelTilePadding * 2.f;
			const float available = ImGui::GetContentRegionAvail().x;
			const float spacing = ImGui::GetStyle().ItemSpacing.x;
			const int columns = std::max(1, static_cast<int>((available + spacing) / (cardWidth + spacing)));

			int column = 0;
			for (const auto& model : models)
			{
				if (column != 0)
				{
					ImGui::SameLine();
				}

				DrawModelTile(model);

				if (++column >= columns)
				{
					column = 0;
				}
			}
		}
	}

	ImGui::End();
}

void EditorUI::DrawControls(RenderDevice* device)
{
	if (controlsOpen)
	{
		if (ImGui::Begin("Controls", &controlsOpen))
		{
			static const char* toneMappers[] = {
				"Disabled",
				"ACES (Hill)",
				"ACES (Narkowicz)",
				"AgX",
				"Khronos PBR Neutral",
				"Reinhard"
			};
			CvarHelpers::Combo("toneMapper", "Tone mapper", toneMappers, IM_ARRAYSIZE(toneMappers));

			CvarHelpers::Checkbox("autoExposure", "Auto exposure");
			ImGui::SameLine();
			ImGui::BeginDisabled(*CvarGet("toneMapper", int) == 0);  // Does nothing without a tone mapper.
			CvarHelpers::Checkbox("exposureFusion", "Local tone mapping");
			ImGui::EndDisabled();

			if (AutoExposure::IsActive())
			{
				CvarHelpers::Slider("exposureCompensation", "Compensation", -5.f, 5.f);
			}

			else
			{
				CvarHelpers::Slider("exposure", "Exposure", 0.f, 50.f);
			}

			if (ImGui::Button("Reload Shaders"))
			{
				Renderer::Get().ReloadShaderPipelines();
			}
		}

		ImGui::End();
	}
}

void EditorUI::DrawEntityHierarchy(entt::registry& registry)
{
	if (entityHierarchyOpen)
	{
		entt::entity selectedEntity = entt::null;

		// Structural changes are deferred until after iteration, since creating or destroying
		// entities inside registry.each() would invalidate the iteration.
		entt::entity entityToDuplicate = entt::null;
		entt::entity entityToDelete = entt::null;
		entt::entity entityToRename = entt::null;
		bool createEntity = false;
		bool submitRename = false;
		bool cancelRename = !registry.valid(renamingEntity);

		if (ImGui::Begin("Entity Hierarchy", &entityHierarchyOpen))
		{
			ImGui::Text("%zu Entities", registry.view<entt::entity>().size());
			ImGui::Separator();

			// NoOpenOverItems to prevent override in the per entity context menu.
			if (ImGui::BeginPopupContextWindow("HierarchyContextMenu", ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems))
			{
				if (ImGui::MenuItem("Create entity"))
					createEntity = true;

				ImGui::EndPopup();
			}

			registry.view<entt::entity>().each([&](auto entity)
			{
				const bool renaming = entity == renamingEntity;

				// Only toggle from the arrow, since clicking the label is used for selecting and renaming.
				ImGuiTreeNodeFlags nodeFlags = ImGuiTreeNodeFlags_OpenOnArrow;

				if (entity == hierarchySelectedEntity)
					nodeFlags |= ImGuiTreeNodeFlags_Selected;

				bool nodeOpen = false;

				ImGui::PushID(static_cast<int32_t>(entity));  // Use the entity as the ID.

				if (renaming)
				{
					const auto& style = ImGui::GetStyle();
					const auto hint = "Entity_" + std::to_string(entt::to_entity(entity));

					// Line up with the label of a tree node, and match its height so that the other rows don't move.
					ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetTreeNodeToLabelSpacing() - style.FramePadding.x);
					ImGui::SetNextItemWidth(-FLT_MIN);
					ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, { style.FramePadding.x, 0.f });

					const bool requestedFocus = entityRenameFocus;
					if (entityRenameFocus)
					{
						entityRenameFocus = false;
						ImGui::SetKeyboardFocusHere();
					}

					submitRename = ImGui::InputTextWithHint("##EntityName", hint.c_str(), entityRenameBuffer, std::size(entityRenameBuffer),
						ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);

					// The field becomes active the frame after requesting focus. From then on, losing focus without submitting is a cancel.
					if (!submitRename && !requestedFocus && !ImGui::IsItemActive())
						cancelRename = true;

					ImGui::PopStyleVar();
				}

				else if (registry.all_of<NameComponent>(entity))
				{
					nodeOpen = ImGui::TreeNodeEx("EntityTreeNode", nodeFlags, "%s", registry.get<NameComponent>(entity).name.c_str());
				}

				else
				{
					// Strip the version info from the entity, we only care about the actual ID.
					nodeOpen = ImGui::TreeNodeEx("EntityTreeNode", nodeFlags, "Entity_%i", entt::to_entity(entity));
				}

				// Check if we need to scroll to this entity.
				if (entity == hierarchySelectedEntity && scrollToSelectedEntity)
				{
					ImGui::SetScrollHereY(0.5f);
					scrollToSelectedEntity = false;
				}

				// Only triggers on left click, not right click.
				if (!renaming && ImGui::IsItemClicked())
				{
					selectedEntity = entity;

					const auto clickCount = ImGui::GetMouseClickedCount(ImGuiMouseButton_Left);

					// Single click shows the property viewer. Avoid taking focus from the hierarchy if it's already visible.
					if (clickCount == 1)
					{
						entityPropertyViewerFocus = !entityPropertyViewerOpen || !entityPropertyViewerVisible;
						entityPropertyViewerOpen = true;
					}

					// Double click renames, unless it was on the arrow.
					else if (clickCount == 2 && !ImGui::IsItemToggledOpen())
					{
						entityToRename = entity;
					}
				}

				// Right-click context menu for the tree node.
				if (!renaming && ImGui::BeginPopupContextItem())
				{
					selectedEntity = entity;  // Consider this a selection.

					if (ImGui::MenuItem("Duplicate"))
						entityToDuplicate = entity;

					if (ImGui::MenuItem("Delete"))
						entityToDelete = entity;

					ImGui::EndPopup();
				}

				if (nodeOpen)
				{
					// #TODO: Draw entity children.

					ImGui::TreePop();
				}

				ImGui::PopID();
			});
		}

		else
		{
			// Collapsed or hidden behind another tab, so the text field can't have focus.
			cancelRename = true;
		}

		ImGui::End();

		// Apply deferred actions.

		// Finish the active rename before anything below starts a new one.
		if (submitRename && entityRenameBuffer[0] != '\0')
		{
			registry.emplace_or_replace<NameComponent>(renamingEntity, std::string{ entityRenameBuffer });
		}

		if (submitRename || cancelRename)
		{
			renamingEntity = entt::null;
		}

		// Check if it's valid first, otherwise deselecting will remove the property viewer.
		if (registry.valid(selectedEntity))
		{
			hierarchySelectedEntity = selectedEntity;
		}

		if (createEntity)
		{
			hierarchySelectedEntity = CreateEntity(registry);
			scrollToSelectedEntity = true;
			entityToRename = hierarchySelectedEntity;
		}

		if (registry.valid(entityToDuplicate))
		{
			hierarchySelectedEntity = DuplicateEntity(registry, entityToDuplicate);
			scrollToSelectedEntity = true;
		}

		if (registry.valid(entityToDelete))
		{
			registry.destroy(entityToDelete);

			// Clear the selection if we just deleted the selected entity.
			if (hierarchySelectedEntity == entityToDelete)
				hierarchySelectedEntity = entt::null;
		}

		if (registry.valid(entityToRename))
		{
			BeginEntityRename(registry, entityToRename);
		}
	}

	else
	{
		renamingEntity = entt::null;
	}
}

void EditorUI::DrawEntityPropertyViewer(entt::registry& registry)
{
	if (entityPropertyViewerOpen)
	{
		if (entityPropertyViewerFocus)
		{
			entityPropertyViewerFocus = false;
			ImGui::SetNextWindowCollapsed(false);
			ImGui::SetNextWindowFocus();
		}

		entityPropertyViewerVisible = ImGui::Begin("Property Viewer", &entityPropertyViewerOpen);
		if (entityPropertyViewerVisible)
		{
			if (registry.valid(hierarchySelectedEntity))
			{
				if (ImGui::Button((char*)ICON_FA_PLUS " Add component"))
				{
					openAddComponentModal = true;
				}

				ImGui::Separator();

				uint32_t componentCount = 0;

				// Deferred until after rendering is done.
				entt::sparse_set* componentToRemove = nullptr;

				for (const auto& [id, meta] : EntityReflection::componentMeta)
				{
					auto* storage = registry.storage(id);

					if (storage && storage->contains(hierarchySelectedEntity))
					{
						++componentCount;

						ImGui::PushID(id);

						// Internal components are engine-managed, don't allow removing them by hand.
						if (!meta.internal)
						{
							if (ImGui::DangerIconButton((char*)ICON_FA_TIMES, "Remove component"))
							{
								componentToRemove = storage;
							}

							ImGui::SameLine();
						}

						ImGui::Text("%s", meta.name);

						meta.render(storage->value(hierarchySelectedEntity), registry, hierarchySelectedEntity);

						ImGui::PopID();

						ImGui::Separator();
					}
				}

				if (componentCount == 0)
				{
					ImGui::Text("No components.");
				}

				if (componentToRemove)
				{
					componentToRemove->remove(hierarchySelectedEntity);
				}
			}

			else
			{
				const auto windowWidth = ImGui::GetWindowSize().x;
				const auto text = "No entity selected.";
				const auto textWidth = ImGui::CalcTextSize(text).x;

				ImGui::SetCursorPosX((windowWidth - textWidth) * 0.5f);
				ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10.f);
				ImGui::TextDisabled(text);
			}

			// Drawn inside the window so the popup shares its ID stack with the button that opens it.
			DrawAddComponentModal(registry);
		}

		ImGui::End();
	}
}

void EditorUI::DrawMetrics(RenderDevice* device, float frameTimeMs)
{
	frameTimes.push_back(frameTimeMs);

	while (frameTimes.size() > frameTimeHistoryCount)
	{
		frameTimes.pop_front();
	}

	if (metricsOpen)
	{
		if (ImGui::Begin("Metrics", &metricsOpen))
		{
			DrawFrameTimeHistory();

			const auto memoryInfo = device->GetResourceManager().QueryMemoryInfo();

			ImGui::Separator();
			ImGui::Text("GPU Memory");

			constexpr auto gigabyte = 1024.f * 1024.f * 1024.f;
			const auto usedFraction = videoMemory.budget > 0 ? (float)videoMemory.usage / videoMemory.budget : 0.f;

			char usageText[64];
			std::snprintf(usageText, std::size(usageText), "%.2f / %.2f GB", videoMemory.usage / gigabyte, videoMemory.budget / gigabyte);

			const auto barColor = usedFraction > 1.f ? IM_COL32(200, 40, 40, 255) : ImGui::GetColorU32(ImGuiCol_PlotHistogram);
			ImGui::PushStyleColor(ImGuiCol_PlotHistogram, barColor);
			ImGui::ProgressBar(std::min(usedFraction, 1.f), { -1.f, 0.f }, usageText);
			ImGui::PopStyleColor();

			ImGui::Text("Card capacity: %.2f GB", videoMemory.capacity / gigabyte);
			ImGui::Text("Buffers (%u objects): %.2f MB", memoryInfo.bufferCount, memoryInfo.bufferBytes / (1024.f * 1024.f));
			ImGui::Text("Textures (%u objects): %.2f MB", memoryInfo.textureCount, memoryInfo.textureBytes / (1024.f * 1024.f));
		}

		ImGui::End();
	}
}

void EditorUI::DrawRenderGraph(RenderDevice* device, RenderGraphResourceManager& resourceManager, TextureHandle depthStencil, TextureHandle scene)
{
	if (renderGraphOpen)
	{
		if (ImGui::Begin("Render Graph", &renderGraphOpen))
		{
			if (ImGui::CollapsingHeader("Settings", ImGuiTreeNodeFlags_DefaultOpen))
			{
				ImGui::Checkbox("Linearize depth", &linearizeDepth);
				ImGui::Checkbox("Allow transient resource reuse", &resourceManager.transientReuse);
			}

			if (linearizeDepth)
			{
				ImGui::GetWindowDrawList()->AddCallback([](auto* list, auto& state)
				{
					state.linearizeDepth = true;
				}, nullptr);
			}

			ImGui::Image(device, depthStencil, { 0.25f, 0.25f });

			if (linearizeDepth)
			{
				ImGui::GetWindowDrawList()->AddCallback([](auto* list, auto& state)
				{
					state.linearizeDepth = false;
				}, nullptr);
			}

			ImGui::Image(device, scene, { 0.25f, 0.25f });
		}

		ImGui::End();
	}
}

void EditorUI::DrawAtmosphereControls(RenderDevice* device, entt::registry& registry, Atmosphere& atmosphere, Clouds& clouds, TextureHandle weather)
{
	if (atmosphereControlsOpen)
	{
		if (ImGui::Begin("Sky Atmosphere", &atmosphereControlsOpen))
		{
			ImGui::Text("General");
			if (registry.valid(atmosphere.sunLight))
			{
				ComponentProperties::RenderTimeOfDayComponent(registry.get<TimeOfDayComponent>(atmosphere.sunLight), registry, atmosphere.sunLight);
			}

			CvarHelpers::Checkbox("atmosphereVisibility", "Render light shafts");
			ImGui::BeginDisabled(*CvarGet("atmosphereVisibility", int) == 0);
			CvarHelpers::Checkbox("atmosphereVisibilityContributeGeometry", "Geometry light shafts");
			CvarHelpers::Checkbox("atmosphereVisibilityContributeClouds", "Cloud light shafts");
			ImGui::EndDisabled();

			ImGui::Separator();

			// Render the weather component, if any, here too for convenience.
			registry.view<WeatherComponent>().each([&registry](auto entity, auto& component)
			{
				ComponentProperties::RenderWeatherComponent(component, registry, entity);
			});

			ImGui::Image(device, weather, { 0.1f, 0.1f });

			ImGui::Separator();

			ImGui::Text("Clouds");

			ImGui::DragFloat("Density scale", &clouds.densityMultiplier, 0.01f, 0.f, 20.f);
			ImGui::SliderInt("Multi-scatter octaves", &clouds.msOctaves, 1, 20);

			static int rayMarchQuality = *CvarGet("cloudRayMarchQuality", int);
			static int lastRayMarchQuality = rayMarchQuality;
			ImGui::TextDisabled("Ray march quality");
			if (ImGui::Button("Low detail"))
				rayMarchQuality = 0;
			ImGui::SameLine();
			if (ImGui::Button("Normal"))
				rayMarchQuality = 1;
			ImGui::SameLine();
			if (ImGui::Button("Ground truth"))
				rayMarchQuality = 2;

			if (rayMarchQuality != lastRayMarchQuality)
			{
				CvarSet("cloudRayMarchQuality", rayMarchQuality);
				lastRayMarchQuality = rayMarchQuality;
			}
			
			CvarHelpers::Slider("cloudRenderScale", "Render scale", 0.1f, 1.f);
			CvarHelpers::Checkbox("cloudShadowMapEnabled", "Cloud shadows");

			// Debug tools.
			static const char* cloudDebugModes[] = {
				"None",
				"Transmittance",
				"Ray march count",
				"Normal vector",
				"Cloud shadow map",
			};
			CvarHelpers::Combo("cloudDebugVisualization", "Debug view", cloudDebugModes, IM_ARRAYSIZE(cloudDebugModes));
			
			ImGui::Separator();

			ImGui::Text("Atmosphere");
			bool dirty = false;
			static float haze = 1;  // Relative to Earth.
			static float lastHaze = -1;

			ImGui::TextDisabled("Presets");
			if (ImGui::Button("Clear sky"))
				haze = 0;
			ImGui::SameLine();
			if (ImGui::Button("Light haze"))
				haze = 20;
			ImGui::SameLine();
			if (ImGui::Button("Heavy haze"))
				haze = 100;

			ImGui::DragFloat("Haze", &haze, 0.5f, 0.f, 100.f);

			if (haze != lastHaze)
				dirty = true;
			lastHaze = haze;

			// Only compute model coefficients if we modified the haze factor.
			if (dirty)
			{
				const auto epsilon = 0.00000001f;
				const auto defaultMie = 0.003996f;
				const auto newMie = haze * defaultMie + epsilon;
				atmosphere.model.mieScattering = { newMie, newMie, newMie };
				atmosphere.model.mieExtinction = { 1.11f * newMie, 1.11f * newMie, 1.11f * newMie };
			}

			ImGui::TextDisabled("Model");
			dirty |= ImGui::DragFloat("Top radius", &atmosphere.model.radiusTop, 0.2f, 6360.f, 10000.f, "%.3f");
			dirty |= ImGui::DragFloat3("Rayleigh scattering", (float*)&atmosphere.model.rayleighScattering, 0.001f, 0.f, 1.f, "%.6f");
			dirty |= ImGui::DragFloat3("Mie scattering", (float*)&atmosphere.model.mieScattering, 0.001f, 0.f, 1.f, "%.6f");
			dirty |= ImGui::DragFloat3("Mie extinction", (float*)&atmosphere.model.mieExtinction, 0.001f, 0.f, 1.f, "%.6f");
			dirty |= ImGui::DragFloat3("Absorption extinction", (float*)&atmosphere.model.absorptionExtinction, 0.001f, 0.f, 1.f, "%.6f");
			dirty |= ImGui::DragFloat3("Surface color", (float*)&atmosphere.model.surfaceColor, 0.01f, 0.f, 1.f, "%.3f");
			dirty |= ImGui::DragFloat3("Solar irradiance", (float*)&atmosphere.model.solarIrradiance, 0.01f, 0.f, 100.f, "%.4f");

			if (dirty)
			{
				atmosphere.MarkModelDirty();
			}
		}

		ImGui::End();
	}
}

void EditorUI::DrawBloomControls(Bloom& bloom)
{
	if (bloomControlsOpen)
	{
		if (ImGui::Begin("Bloom", &bloomControlsOpen))
		{
			ImGui::DragFloat("Intensity", &bloom.intensity, 0.01f, 0.f, 1.f, "%.2f");
			ImGui::DragFloat("Internal blend", &bloom.internalBlend, 0.01f, 0.f, 1.f, "%.2f");
		}

		ImGui::End();
	}
}

void EditorUI::DrawShadowControls()
{
	if (shadowControlsOpen)
	{
		if (ImGui::Begin("Shadows", &shadowControlsOpen))
		{
			CvarHelpers::Checkbox("rayTracingEnabled", "Ray tracing");

			ImGui::BeginDisabled(*CvarGet("rayTracingEnabled", int) == 0);
			CvarHelpers::Checkbox("rtShadowsEnabled", "RT shadows");
			CvarHelpers::Checkbox("rtShadowDenoiserEnabled", "RT denoising");
			CvarHelpers::Slider("rtShadowSpatialRadius", "RT denoise spatial radius", 0, 12);
			ImGui::Separator();
			CvarHelpers::Checkbox("rtDebugView", "Debugging");
			ImGui::EndDisabled();
		}

		ImGui::End();
	}
}

void EditorUI::DrawPathTracerControls(const PathTracer& pathTracer)
{
	if (pathTracerControlsOpen)
	{
		if (ImGui::Begin("Path Tracer", &pathTracerControlsOpen))
		{
			if (!pathTracer.IsSupported())
			{
				ImGui::TextWrapped("Requires ray tracing, which is disabled or not supported.");
			}

			ImGui::BeginDisabled(!pathTracer.IsSupported());
			CvarHelpers::Checkbox("pathTracerEnabled", "Enabled");
			ImGui::Text("Samples per pixel: %u", pathTracer.GetSampleCount());
			ImGui::Separator();
			CvarHelpers::Slider("pathTracerSplit", "Split", 0.f, 1.f);
			CvarHelpers::Slider("pathTracerSamplesPerFrame", "Samples per frame", 1, 16);
			CvarHelpers::Slider("pathTracerMaxBounces", "Max bounces", 0, 1024);
			CvarHelpers::Checkbox("pathTracerJitter", "Antialiasing");

			if (ImGui::CollapsingHeader("Validation"))
			{
				constexpr const char* materialModes[] = { "Normal", "No multiple scattering", "Only diffuse" };
				constexpr const char* samplers[] = { "Sobol", "White noise" };
				constexpr const char* sunSampling[] = { "MIS", "Only light", "Only BSDF" };
				constexpr const char* channels[] = { "All", "Red", "Green", "Blue" };

				CvarHelpers::Checkbox("pathTracerFurnace", "White furnace");
				CvarHelpers::Combo("pathTracerMaterialMode", "Materials", materialModes, static_cast<int>(std::size(materialModes)));
				CvarHelpers::Combo("pathTracerSampler", "Random numbers", samplers, static_cast<int>(std::size(samplers)));
				CvarHelpers::Combo("pathTracerSunSampling", "Sun sampling", sunSampling, static_cast<int>(std::size(sunSampling)));
				CvarHelpers::Combo("pathTracerColorChannel", "Color channel", channels, static_cast<int>(std::size(channels)));
			}
			ImGui::EndDisabled();
		}

		ImGui::End();
	}
}

void EditorUI::DrawRenderVisualizer(RenderDevice* device, ClusteredLightCulling& clusteredCulling, TextureHandle overlay)
{
	// We don't draw the overlay until the next frame, so just save it here.
	// #TODO: Bit of a scuffed solution, and causing a crash sometimes when changing overlays!
	overlayTexture = overlay;

	if (renderVisualizerOpen)
	{
		if (ImGui::Begin("Render Visualizer", &renderVisualizerOpen))
		{
			ImGui::Combo("Active overlay", (int*)&activeOverlay, [](void*, int index, const char** output)
			{
				auto overlay = (RenderOverlay)index;

				switch (overlay)
				{
				case RenderOverlay::None: *output = "None"; break;
				case RenderOverlay::Clusters: *output = "Clusters"; break;
				case RenderOverlay::HiZ: *output = "Hierarchical depth pyramid"; break;
				default: return false;
				}

				return true;
			}, nullptr, 3);  // Note: Make sure to update the hardcoded count when new overlays are added.

			ImGui::Separator();

			if (activeOverlay != RenderOverlay::None)
			{
				if (!renderOverlayOnScene)
				{
					ImGui::Text("Drag the overlay onto the scene to view.");

					ImGui::ImageButton("##OverlayDragButton", device, overlay, { 0.25f, 0.25f });

					if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_None))
					{
						ImGui::SetDragDropPayload("RenderOverlay", nullptr, 0);

						ImGui::ImageButton("##OverlayDragPreview", device, overlay, { 0.1f, 0.1f }, { 0.f, 0.f }, { 1.f, 1.f }, { 1.f, 1.f, 1.f, 0.5f });

						ImGui::EndDragDropSource();
					}
				}

				else
				{
					ImGui::Text("Overlay enabled.");
				}
			}

			else
			{
				ImGui::Text("No active overlay.");
			}

			ImGui::SliderFloat("Overlay alpha", &overlayAlpha, 0.05f, 1.f, "%.2f");
		}

		ImGui::End();
	}
}

void EditorUI::AddConsoleMessage(const std::string& message)
{
	std::scoped_lock lock{ consoleMutex };

	consoleMessages.push_back(message);

	if (consoleFullyScrolled)
	{
		needsScrollUpdate = true;
	}
}