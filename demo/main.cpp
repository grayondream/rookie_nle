#include <SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "demo/demo_controller.h"
#include "demo/sdl_audio_sink.h"
#include "imgui.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_sdlrenderer2.h"

namespace {

constexpr const char* kDefaultMediaPath =
    "/media/sda1/downloads/videos/bilibili/minecraft/"
    "无限取出所有材料！完结 我的世界 多方块笙息空岛.mp4";

struct PreviewTexture {
    SDL_Texture* texture{nullptr};
    int width{0};
    int height{0};
    std::uint64_t sequence{0};

    ~PreviewTexture() {
        destroy();
    }

    void destroy() {
        if (texture != nullptr) {
            SDL_DestroyTexture(texture);
            texture = nullptr;
        }
        width = 0;
        height = 0;
        sequence = 0;
    }

    bool update(SDL_Renderer* renderer, const rookie::nle::PreviewFrame& frame) {
        if (frame.image == nullptr || frame.sequence == sequence) {
            return false;
        }
        const rookie::nle::Resolution resolution =
            frame.resolution.valid() ? frame.resolution : frame.image->desc.resolution;
        if (!resolution.valid()) {
            return false;
        }
        const std::size_t row_bytes = static_cast<std::size_t>(resolution.width) * 4U;
        const std::size_t required_bytes =
            row_bytes * static_cast<std::size_t>(resolution.height);
        if (frame.image->bytes.size() < required_bytes) {
            return false;
        }
        if (texture == nullptr || width != resolution.width || height != resolution.height) {
            destroy();
            texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                                        resolution.width, resolution.height);
            if (texture == nullptr) {
                return false;
            }
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
            width = resolution.width;
            height = resolution.height;
        }
        if (SDL_UpdateTexture(texture, nullptr, frame.image->bytes.data(),
                              static_cast<int>(row_bytes)) != 0) {
            return false;
        }
        sequence = frame.sequence;
        return true;
    }
};

std::string format_time(rookie::nle::FrameNumber frame, rookie::nle::Rational frame_rate) {
    if (!frame_rate.valid() || frame_rate.num <= 0 || frame_rate.den <= 0) {
        return "00:00.000";
    }
    const double seconds = static_cast<double>(frame) * static_cast<double>(frame_rate.den) /
                           static_cast<double>(frame_rate.num);
    const int total_ms = std::max(0, static_cast<int>(seconds * 1000.0));
    const int minutes = total_ms / 60000;
    const int seconds_part = (total_ms / 1000) % 60;
    const int millis = total_ms % 1000;
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "%02d:%02d.%03d", minutes, seconds_part, millis);
    return std::string(buffer);
}

void apply_style() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0F;
    style.FrameRounding = 4.0F;
    style.GrabRounding = 4.0F;
    style.WindowPadding = ImVec2(12.0F, 10.0F);
    style.ItemSpacing = ImVec2(8.0F, 6.0F);
}

std::string uppercase_ascii(std::string text) {
    for (char& character : text) {
        character = static_cast<char>(
            std::toupper(static_cast<unsigned char>(character)));
    }
    return text;
}

float port_fraction(int index, std::size_t count) {
    if (count <= 1U) {
        return 0.5F;
    }
    const int clamped = std::clamp(index, 0, static_cast<int>(count) - 1);
    return static_cast<float>(clamped + 1) / static_cast<float>(count + 1U);
}

std::string join_resources(const std::vector<std::string>& resources) {
    std::string result;
    for (std::size_t index = 0; index < resources.size(); ++index) {
        if (index > 0U) {
            result += ",";
        }
        result += resources[index];
    }
    return result;
}

std::string describe_port(const rookie::nle::PipelinePortSnapshot& port) {
    std::string text = port.name + " : " + port.data_type;
    if (!port.format.empty()) {
        text += " " + port.format;
    }
    if (port.resolution.valid()) {
        text += " " + std::to_string(port.resolution.width) + "x" +
                std::to_string(port.resolution.height);
    }
    if (port.frame_rate.valid() && port.frame_rate.num > 0 && port.frame_rate.den > 0) {
        text += " @" + std::to_string(port.frame_rate.num) + "/" +
                std::to_string(port.frame_rate.den);
    }
    if (port.connected) {
        text += " <- " + port.connected_node + ":" + std::to_string(port.connected_port);
    }
    return text;
}

void draw_pipeline_graph(const rookie::nle::PipelineSnapshot& snapshot) {
    if (snapshot.nodes.empty()) {
        ImGui::TextDisabled("No active pipeline nodes for this frame.");
        return;
    }
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 available = ImGui::GetContentRegionAvail();
    const auto& nodes = snapshot.nodes;
    std::unordered_map<std::string, std::size_t> index_of;
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        index_of[nodes[index].id] = index;
    }

    std::vector<int> depth(nodes.size(), 0);
    for (std::size_t pass = 0; pass < nodes.size(); ++pass) {
        bool changed = false;
        for (const auto& edge : snapshot.edges) {
            const auto from = index_of.find(edge.from);
            const auto to = index_of.find(edge.to);
            if (from == index_of.end() || to == index_of.end()) {
                continue;
            }
            const int candidate = depth[from->second] + 1;
            if (candidate > depth[to->second]) {
                depth[to->second] = candidate;
                changed = true;
            }
        }
        if (!changed) {
            break;
        }
    }
    const int max_depth = *std::max_element(depth.begin(), depth.end());

    std::vector<std::string> lanes;
    auto lane_index = [&lanes](const std::string& lane) {
        for (std::size_t index = 0; index < lanes.size(); ++index) {
            if (lanes[index] == lane) {
                return static_cast<int>(index);
            }
        }
        lanes.push_back(lane);
        return static_cast<int>(lanes.size() - 1);
    };
    if (std::any_of(nodes.begin(), nodes.end(), [](const auto& node) {
            return node.lane == "video";
        })) {
        lane_index("video");
    }
    if (std::any_of(nodes.begin(), nodes.end(), [](const auto& node) {
            return node.lane == "audio";
        })) {
        lane_index("audio");
    }
    std::vector<int> lane_of(nodes.size(), 0);
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        const std::string lane = nodes[index].lane.empty() ? "video" : nodes[index].lane;
        lane_of[index] = lane_index(lane);
    }

    std::vector<std::unordered_map<int, int>> depth_counts(lanes.size());
    std::vector<int> lane_rows(lanes.size(), 1);
    std::vector<int> row_of(nodes.size(), 0);
    for (std::size_t index = 0; index < nodes.size(); ++index) {
        const int lane = lane_of[index];
        const int row = depth_counts[lane][depth[index]]++;
        row_of[index] = row;
        lane_rows[lane] = std::max(lane_rows[lane], row + 1);
    }

    constexpr float kCardWidth = 170.0F;
    constexpr float kCardHeight = 56.0F;
    constexpr float kGapX = 30.0F;
    constexpr float kGapY = 10.0F;
    constexpr float kLeftMargin = 66.0F;
    constexpr float kTopMargin = 6.0F;
    constexpr float kRightMargin = 12.0F;
    constexpr float kLaneGap = 12.0F;

    std::vector<float> lane_tops(lanes.size(), kTopMargin);
    float lane_y = kTopMargin;
    for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
        lane_tops[lane] = lane_y;
        const float lane_height =
            static_cast<float>(lane_rows[lane]) * kCardHeight +
            static_cast<float>(lane_rows[lane] - 1) * kGapY;
        lane_y += lane_height + kLaneGap;
    }
    const float content_width =
        kLeftMargin + static_cast<float>(max_depth + 1) * kCardWidth +
        static_cast<float>(max_depth) * kGapX + kRightMargin;
    const float content_height = std::max(kTopMargin * 2.0F, lane_y - kLaneGap + kTopMargin);
    ImGui::Dummy(ImVec2(std::max(available.x, content_width),
                        std::max(available.y, content_height)));
    ImDrawList* draw_list = ImGui::GetWindowDrawList();

    auto card_position = [&](std::size_t index) {
        const int lane = lane_of[index];
        const float x = origin.x + kLeftMargin +
                        static_cast<float>(depth[index]) * (kCardWidth + kGapX);
        const float y = origin.y + lane_tops[lane] +
                        static_cast<float>(row_of[index]) * (kCardHeight + kGapY);
        return ImVec2(x, y);
    };

    for (std::size_t lane = 0; lane < lanes.size(); ++lane) {
        const bool audio = lanes[lane] == "audio";
        const ImU32 color = audio ? IM_COL32(236, 172, 88, 230)
                                  : IM_COL32(96, 184, 238, 230);
        const std::string label = uppercase_ascii(lanes[lane]);
        draw_list->AddText(ImVec2(origin.x + 10.0F, origin.y + lane_tops[lane] + 6.0F),
                           color, label.c_str());
    }

    for (const auto& edge : snapshot.edges) {
        const auto from = index_of.find(edge.from);
        const auto to = index_of.find(edge.to);
        if (from == index_of.end() || to == index_of.end() || from->second == to->second) {
            continue;
        }
        const ImVec2 from_pos = card_position(from->second);
        const ImVec2 to_pos = card_position(to->second);
        const float from_y =
            from_pos.y + kCardHeight * port_fraction(edge.from_port,
                                                     nodes[from->second].outputs.size());
        const float to_y = to_pos.y + kCardHeight * port_fraction(
                                             edge.to_port, nodes[to->second].inputs.size());
        const ImVec2 p1(from_pos.x + kCardWidth, from_y);
        const ImVec2 p2(to_pos.x, to_y);
        const float bend = std::max(18.0F, std::abs(p2.x - p1.x) * 0.45F);
        const ImVec2 c1(p1.x + bend, p1.y);
        const ImVec2 c2(p2.x - bend, p2.y);
        const ImU32 edge_color =
            lane_of[from->second] == lane_of[to->second] &&
                    (nodes[from->second].lane == "audio" ||
                     nodes[to->second].lane == "audio")
                ? IM_COL32(210, 155, 84, 190)
                : IM_COL32(130, 168, 200, 190);
        draw_list->AddBezierCubic(p1, c1, c2, p2, edge_color, 1.6F, 0);
        const float dx = p2.x - c2.x;
        const float dy = p2.y - c2.y;
        const float length = std::sqrt(dx * dx + dy * dy);
        if (length > 0.001F) {
            const float ux = dx / length;
            const float uy = dy / length;
            const ImVec2 base(p2.x - ux * 8.0F, p2.y - uy * 8.0F);
            const ImVec2 side(-uy * 4.5F, ux * 4.5F);
            draw_list->AddTriangleFilled(
                p2, ImVec2(base.x + side.x, base.y + side.y),
                ImVec2(base.x - side.x, base.y - side.y), edge_color);
        }
    }

    for (std::size_t index = 0; index < nodes.size(); ++index) {
        const auto& node = nodes[index];
        const ImVec2 pos = card_position(index);
        const ImVec2 min = pos;
        const ImVec2 max(pos.x + kCardWidth, pos.y + kCardHeight);
        const bool audio = node.lane == "audio";
        ImU32 border = audio ? IM_COL32(236, 172, 88, 255)
                             : IM_COL32(96, 184, 238, 255);
        ImU32 background = audio ? IM_COL32(66, 48, 32, 255)
                                 : IM_COL32(25, 49, 72, 255);
        if (node.kind == "output" || node.kind == "audio_sink") {
            border = IM_COL32(116, 220, 170, 255);
            background = audio ? IM_COL32(38, 62, 48, 255)
                               : IM_COL32(25, 60, 52, 255);
        } else if (node.kind == "audio_playback") {
            border = IM_COL32(246, 132, 92, 255);
        }
        draw_list->AddRectFilled(min, max, background, 6.0F);
        draw_list->AddRect(min, max, border, 6.0F, 0, 1.6F);
        draw_list->AddRectFilled(min, ImVec2(min.x + 4.0F, max.y), border, 3.0F);

        std::string meta = node.kind;
        if (!node.work_kind.empty()) {
            meta += " · " + node.work_kind;
        }
        meta += " · in " + std::to_string(node.inputs.size()) + " out " +
                std::to_string(node.outputs.size());
        if (!node.resources.empty()) {
            meta += " · " + join_resources(node.resources);
        }
        draw_list->PushClipRect(ImVec2(min.x + 9.0F, min.y + 3.0F),
                                ImVec2(max.x - 6.0F, max.y - 3.0F), true);
        draw_list->AddText(ImGui::GetFont(), 14.0F, ImVec2(min.x + 10.0F, min.y + 4.0F),
                           IM_COL32(242, 246, 250, 255), node.label.c_str());
        draw_list->AddText(ImGui::GetFont(), 11.5F, ImVec2(min.x + 10.0F, min.y + 23.0F),
                           IM_COL32(190, 204, 218, 255), node.detail.c_str());
        draw_list->AddText(ImGui::GetFont(), 10.5F, ImVec2(min.x + 10.0F, min.y + 39.0F),
                           border, meta.c_str());
        draw_list->PopClipRect();

        for (std::size_t port = 0; port < node.inputs.size(); ++port) {
            const float y =
                pos.y + kCardHeight * port_fraction(static_cast<int>(port), node.inputs.size());
            const ImU32 color = node.inputs[port].connected ? IM_COL32(126, 226, 176, 255)
                                                            : IM_COL32(120, 138, 156, 255);
            draw_list->AddCircleFilled(ImVec2(pos.x, y), 3.2F, color);
        }
        for (std::size_t port = 0; port < node.outputs.size(); ++port) {
            const float y = pos.y + kCardHeight * port_fraction(static_cast<int>(port),
                                                                node.outputs.size());
            const ImU32 color = node.outputs[port].connected
                                    ? IM_COL32(126, 226, 176, 255)
                                    : IM_COL32(120, 138, 156, 255);
            draw_list->AddCircleFilled(ImVec2(pos.x + kCardWidth, y), 3.2F, color);
        }

        if (ImGui::IsMouseHoveringRect(min, max)) {
            if (ImGui::BeginTooltip()) {
                ImGui::Text("%s  [%s]", node.label.c_str(), node.kind.c_str());
                ImGui::TextDisabled("id: %s", node.id.c_str());
                ImGui::Text("domain: %s   lane: %s   work: %s", node.domain.c_str(),
                            node.lane.c_str(),
                            node.work_kind.empty() ? "-" : node.work_kind.c_str());
                if (!node.resources.empty()) {
                    ImGui::Text("resources: %s", join_resources(node.resources).c_str());
                }
                if (node.required_caps != 0) {
                    ImGui::TextDisabled("required_caps: 0x%llx",
                                        static_cast<unsigned long long>(node.required_caps));
                }
                if (node.stateful || node.range_analysis) {
                    ImGui::TextDisabled("stateful: %s   range_analysis: %s",
                                        node.stateful ? "yes" : "no",
                                        node.range_analysis ? "yes" : "no");
                }
                if (!node.cache_key.empty()) {
                    ImGui::TextDisabled("cache_key: %s", node.cache_key.c_str());
                }
                if (!node.detail.empty()) {
                    ImGui::Separator();
                    ImGui::TextWrapped("%s", node.detail.c_str());
                }
                if (!node.inputs.empty()) {
                    ImGui::SeparatorText("Inputs");
                    for (const auto& port : node.inputs) {
                        ImGui::BulletText("%s", describe_port(port).c_str());
                    }
                }
                if (!node.outputs.empty()) {
                    ImGui::SeparatorText("Outputs");
                    for (const auto& port : node.outputs) {
                        ImGui::BulletText("%s", describe_port(port).c_str());
                    }
                }
                ImGui::EndTooltip();
            }
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::filesystem::path media_path =
        argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path(kDefaultMediaPath);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");

    SDL_Window* window = SDL_CreateWindow(
        "Rookie NLE Playback Demo", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 800,
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (window == nullptr) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_Renderer* renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (renderer == nullptr) {
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (renderer == nullptr) {
        std::fprintf(stderr, "SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    io.IniFilename = nullptr;
    apply_style();
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer2_Init(renderer);

    auto audio_sink = std::make_shared<rookie::nle::demo::SdlAudioSink>();
    auto created =
        rookie::nle::demo::DemoController::create(media_path, std::move(audio_sink));
    if (!created.ok()) {
        std::fprintf(stderr, "Failed to open demo media: %s\n", created.status().message().c_str());
        ImGui_ImplSDLRenderer2_Shutdown();
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    auto controller = std::move(created).value();
    PreviewTexture preview;
    bool show_pipeline = true;

    bool running = true;
    while (running) {
        SDL_Event event;
        while (SDL_PollEvent(&event) != 0) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT) {
                running = false;
            }
            if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE &&
                event.window.windowID == SDL_GetWindowID(window)) {
                running = false;
            }
        }

        controller->poll();
        const auto latest_frame = controller->latest_frame();
        if (latest_frame.has_value()) {
            preview.update(renderer, *latest_frame);
        }

        ImGui_ImplSDLRenderer2_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        const bool ready = controller->ready();
        const auto pipeline_snapshot = controller->pipeline_snapshot();
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            running = false;
        }
        if (ready && !io.WantTextInput) {
            if (ImGui::IsKeyPressed(ImGuiKey_Space)) {
                controller->toggle_playback();
            }
            if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
                controller->step(-1);
            }
            if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
                controller->step(1);
            }
        }

        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        const ImGuiWindowFlags window_flags =
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;
        ImGui::Begin("Rookie NLE Playback Demo", nullptr, window_flags);

        ImGui::TextUnformatted("Rookie NLE Playback Demo");
        ImGui::SameLine();
        ImGui::TextDisabled("| %s", controller->status().c_str());
        ImGui::Separator();

        if (controller->failed()) {
            ImGui::TextColored(ImVec4(1.0F, 0.38F, 0.38F, 1.0F), "%s",
                               controller->error().c_str());
        }

        const float controls_height = 78.0F;
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const float pipeline_height =
            show_pipeline ? std::clamp(available.y * 0.28F, 172.0F, 230.0F) : 0.0F;
        const float video_width = std::max(1.0F, available.x);
        const float video_height =
            std::max(120.0F, available.y - controls_height - pipeline_height);
        const ImVec2 region_min = ImGui::GetCursorScreenPos();
        const ImVec2 region_max(region_min.x + video_width, region_min.y + video_height);
        ImGui::GetWindowDrawList()->AddRectFilled(region_min, region_max,
                                                  IM_COL32(10, 10, 14, 255));

        if (preview.texture != nullptr && preview.width > 0 && preview.height > 0) {
            const float scale = std::min(video_width / static_cast<float>(preview.width),
                                         video_height / static_cast<float>(preview.height));
            const ImVec2 image_size(static_cast<float>(preview.width) * scale,
                                    static_cast<float>(preview.height) * scale);
            const ImVec2 image_pos(region_min.x + (video_width - image_size.x) * 0.5F,
                                   region_min.y + (video_height - image_size.y) * 0.5F);
            ImGui::SetCursorScreenPos(image_pos);
            const ImTextureID texture_id =
                static_cast<ImTextureID>(reinterpret_cast<std::uintptr_t>(preview.texture));
            ImGui::Image(ImTextureRef(texture_id), image_size);
        } else if (controller->loading()) {
            const char* message = "Loading media...";
            const ImVec2 text_size = ImGui::CalcTextSize(message);
            ImGui::SetCursorScreenPos(
                ImVec2(region_min.x + (video_width - text_size.x) * 0.5F,
                       region_min.y + (video_height - text_size.y) * 0.5F));
            ImGui::TextUnformatted(message);
        }
        ImGui::SetCursorScreenPos(ImVec2(region_min.x, region_max.y + 8.0F));

        ImGui::BeginDisabled(!ready);
        if (ImGui::Button(controller->playing() ? "Pause" : "Play", ImVec2(72.0F, 0.0F))) {
            controller->toggle_playback();
        }
        ImGui::SameLine();
        if (ImGui::Button("|<", ImVec2(40.0F, 0.0F))) {
            controller->seek(0);
        }
        ImGui::SameLine();
        if (ImGui::Button("<", ImVec2(36.0F, 0.0F))) {
            controller->step(-1);
        }
        ImGui::SameLine();
        if (ImGui::Button(">", ImVec2(36.0F, 0.0F))) {
            controller->step(1);
        }
        ImGui::SameLine();
        bool loop = controller->loop();
        if (ImGui::Checkbox("Loop", &loop)) {
            controller->set_loop(loop);
        }
        ImGui::SameLine();
        ImGui::Checkbox("Nodes", &show_pipeline);
        ImGui::SameLine();
        const rookie::nle::FrameNumber duration = controller->duration();
        const rookie::nle::FrameNumber current_frame = controller->current_frame();
        const std::string current_time = format_time(current_frame, controller->frame_rate());
        const std::string total_time =
            format_time(std::max<rookie::nle::FrameNumber>(0, duration - 1),
                        controller->frame_rate());
        ImGui::Text("%s / %s   frame %lld / %lld", current_time.c_str(), total_time.c_str(),
                    static_cast<long long>(current_frame),
                    static_cast<long long>(std::max<rookie::nle::FrameNumber>(0, duration - 1)));

        ImS64 slider_frame = static_cast<ImS64>(current_frame);
        ImS64 slider_min = 0;
        ImS64 slider_max = static_cast<ImS64>(std::max<rookie::nle::FrameNumber>(0, duration - 1));
        ImGui::SetNextItemWidth(-1.0F);
        if (ImGui::SliderScalar("##timeline", ImGuiDataType_S64, &slider_frame, &slider_min,
                                &slider_max, "%lld")) {
            controller->seek(static_cast<rookie::nle::FrameNumber>(slider_frame));
        }
        ImGui::EndDisabled();

        if (show_pipeline) {
            const float panel_top = region_min.y + video_height + controls_height;
            const float panel_height =
                std::max(60.0F, available.y - video_height - controls_height);
            ImGui::SetCursorScreenPos(ImVec2(region_min.x, panel_top));
            if (ImGui::BeginChild("##pipeline_panel", ImVec2(available.x, panel_height), true,
                                  ImGuiWindowFlags_HorizontalScrollbar)) {
                if (pipeline_snapshot.has_value()) {
                    const auto& snapshot = pipeline_snapshot.value();
                    ImGui::TextUnformatted("Pipeline Nodes");
                    ImGui::SameLine();
                    ImGui::TextDisabled("| v%llu | frame %lld | %s | %zu nodes / %zu edges",
                                        static_cast<unsigned long long>(
                                            snapshot.timeline_version),
                                        static_cast<long long>(snapshot.frame),
                                        snapshot.audio_driven ? "audio clock" : "system clock",
                                        snapshot.nodes.size(), snapshot.edges.size());
                    ImGui::Separator();
                    draw_pipeline_graph(snapshot);
                } else {
                    ImGui::TextDisabled("Pipeline snapshot is not available yet.");
                }
            }
            ImGui::EndChild();
        }

        ImGui::End();
        ImGui::Render();

        SDL_SetRenderDrawColor(renderer, 18, 18, 22, 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
        SDL_RenderPresent(renderer);
    }

    controller.reset();
    preview.destroy();
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
