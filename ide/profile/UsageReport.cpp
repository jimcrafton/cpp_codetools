#include "UsageReport.h"

#include "ProgramUsageModel.h"

#include <mcp/json.h>

#include <cmath>

namespace codetools
{
    namespace
    {
        using Clock = profile::Clock;

        const char* stateName(const ProgramUsageModel& model)
        {
            switch (model.state())
            {
            case ProgramUsageModel::State::None:
                return "none";
            case ProgramUsageModel::State::Ended:
                return model.letGo() ? "detached" : "ended";
            default:
                break;
            }
            return model.paused() ? "paused" : "running";
        }

        const char* kindName(ProgramUsageModel::Mark::Kind kind)
        {
            switch (kind)
            {
            case ProgramUsageModel::Mark::Kind::Breakpoint:
                return "breakpoint";
            case ProgramUsageModel::Mark::Kind::Exception:
                return "exception";
            default:
                break;
            }
            return "output";
        }

        double rounded(double value)
        {
            return std::round(value * 100.0) / 100.0;
        }

        void addCounts(mcp::ResultBuilder& b, const char* key, const profile::UsageCounts& counts)
        {
            b.beginObject(key);
            b.num("threads", counts.threads).num("handles", counts.handles).num("gdiObjects", counts.gdiObjects).num("userObjects", counts.userObjects);
            b.end();
        }
    }

    std::string usageReport(const ProgramUsageModel& model, std::size_t points)
    {
        const auto seconds = [&model](Clock::time_point at) { return rounded(std::chrono::duration<double>(at - model.from()).count()); };
        mcp::ResultBuilder b;
        b.str("state", stateName(model));
        if (model.state() == ProgramUsageModel::State::None)
        {
            return mcp::toJsonText(b.finish());
        }
        b.str("program", model.name()).boolean("debugged", model.how() == ProgramUsageModel::How::Debug);
        const profile::UsageHistory& history = model.history();
        const std::optional<profile::UsagePoint>& latest = model.latest();
        if (latest)
        {
            b.num("seconds", seconds(latest->at));
            b.beginObject("latest");
            b.num("cores", rounded(latest->cores)).num("privateBytes", static_cast<double>(latest->privateBytes)).num("workingSet", static_cast<double>(latest->workingSet));
            if (latest->counts)
            {
                addCounts(b, "counts", *latest->counts);
            }
            b.beginArray("processes");
            for (const profile::UsagePoint::Process& process : latest->processes)
            {
                b.beginObject();
                b.str("name", process.name).num("cores", rounded(process.cores)).num("privateBytes", static_cast<double>(process.privateBytes));
                b.end();
            }
            b.end().end();

            // One entry of everything.
            const profile::UsageHistory::Entry all = history.thinned(model.from(), model.to(), 1).front();
            b.beginObject("peak");
            b.num("cores", rounded(all.maxCores)).num("privateBytes", static_cast<double>(history.peakPrivateBytes()));
            if (all.mostCounts)
            {
                addCounts(b, "counts", *all.mostCounts);
            }
            b.end();
        }
        b.beginArray("series");
        for (const profile::UsageHistory::Entry& entry : history.thinned(model.from(), latest ? latest->at : model.to(), points))
        {
            b.beginObject();
            b.num("from", seconds(entry.from)).num("to", seconds(entry.to));
            b.num("minCores", rounded(entry.minCores)).num("maxCores", rounded(entry.maxCores));
            b.num("minPrivateBytes", static_cast<double>(entry.minPrivateBytes)).num("maxPrivateBytes", static_cast<double>(entry.maxPrivateBytes));
            if (entry.mostCounts)
            {
                addCounts(b, "mostCounts", *entry.mostCounts);
            }
            b.end();
        }
        b.end();
        b.beginArray("pauses");
        for (const ProgramUsageModel::Pause& pause : model.pauses())
        {
            b.beginObject();
            b.num("from", seconds(pause.from));
            if (pause.to)
            {
                b.num("to", seconds(*pause.to));
            }
            b.end();
        }
        b.end();
        b.beginArray("events");
        for (const ProgramUsageModel::Mark& mark : model.marks())
        {
            b.beginObject();
            b.num("at", seconds(mark.at)).str("kind", kindName(mark.kind)).str("text", mark.text);
            if (!mark.file.empty())
            {
                b.str("file", mark.file).num("line", static_cast<double>(mark.line));
            }
            b.end();
        }
        b.end();
        if (model.marksLeftOut() > 0)
        {
            b.num("eventsLeftOut", static_cast<double>(model.marksLeftOut()));
        }
        return mcp::toJsonText(b.finish());
    }
}
