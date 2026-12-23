// The performance report of docs/design/13-Testing.md section 13.9.

#include "PerfReport.h"

#include "Basalt/FileSystem/FileSystem.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <utility>
#include <vector>

namespace Basalt::Editor
{
	float NearestRankPercentile(std::span<const float> samples, float percentile)
	{
		if (samples.empty()) return 0.0f;
		// The nearest-rank method: rank ceil(p/100 * n), counting from the smallest.
		// Clamped into the span because a caller may ask for the 100th percentile and
		// for a rounding of a sample count that lands one past the end.
		const double rank = std::ceil(percentile * 0.01 * static_cast<double>(samples.size()));
		// Rank 0 is what the 0th percentile asks for and has no rank: it answers the
		// smallest sample rather than reading one past the start with an unsigned
		// subtraction that would have wrapped.
		const std::size_t index =
			rank < 1.0 ? 0u : std::clamp<std::size_t>(static_cast<std::size_t>(std::llrint(rank)) - 1, 0, samples.size() - 1);

		std::vector<float> sorted(samples.begin(), samples.end());
		std::sort(sorted.begin(), sorted.end());
		return sorted[index];
	}

	float Mean(std::span<const float> samples)
	{
		if (samples.empty()) return 0.0f;
		const double total = std::accumulate(samples.begin(), samples.end(), 0.0);
		return static_cast<float>(total / static_cast<double>(samples.size()));
	}

	Json::Document ToJson(const PerfReport& report)
	{
		Json::Document document = Json::Document::object();
		document["Format"] = "PerfReport";
		document["Version"] = 1;
		document["EngineVersion"] = report.EngineVersion;
		document["Commit"] = report.Commit;
		document["Gpu"] = report.Gpu;
		document["Scene"] = report.Scene;
		document["Quality"] = report.Quality;

		Json::Document size = Json::Document::array();
		size.push_back(static_cast<std::int64_t>(report.Width));
		size.push_back(static_cast<std::int64_t>(report.Height));
		document["Size"] = std::move(size);

		document["WarmupFrames"] = static_cast<std::int64_t>(report.WarmupFrames);
		document["Frames"] = static_cast<std::int64_t>(report.Frames);

		const std::span<const float> cpu = report.CpuFrameMs;
		const std::span<const float> gpu = report.GpuFrameMs;
		Json::Document cpuJson = Json::Document::object();
		cpuJson["Mean"] = Mean(cpu);
		cpuJson["P95"] = NearestRankPercentile(cpu, 95.0f);
		cpuJson["P99"] = NearestRankPercentile(cpu, 99.0f);
		document["CpuFrameMs"] = std::move(cpuJson);

		Json::Document gpuJson = Json::Document::object();
		gpuJson["Mean"] = Mean(gpu);
		gpuJson["P95"] = NearestRankPercentile(gpu, 95.0f);
		document["GpuFrameMs"] = std::move(gpuJson);

		Json::Document passes = Json::Document::array();
		for (const auto& [name, mean] : report.PassGpuMs)
		{
			Json::Document pass = Json::Document::object();
			pass["Name"] = name;
			pass["Mean"] = mean;
			passes.push_back(std::move(pass));
		}
		document["GpuPassMs"] = std::move(passes);

		document["DrawCalls"] = static_cast<double>(report.DrawCalls);
		document["Instances"] = static_cast<double>(report.Instances);
		document["Triangles"] = static_cast<double>(report.Triangles);
		document["GpuMemoryBytes"] = static_cast<std::int64_t>(report.GpuMemoryBytes);
		document["LuaMemoryKB"] = static_cast<std::int64_t>(report.LuaMemoryKB);
		document["ScriptErrors"] = static_cast<std::int64_t>(report.ScriptErrors);
		return document;
	}

	Result<void> WritePerfReport(const std::filesystem::path& path, const PerfReport& report)
	{
		std::error_code code;
		std::filesystem::create_directories(path.parent_path(), code);
		const Json::Document document = ToJson(report);
		return FileSystem::WriteText(path, Json::Dump(document));
	}
} // namespace Basalt::Editor
