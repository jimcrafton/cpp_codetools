#include <claudepanel/usage.h>

#include <cstdio>

namespace claudepanel {

namespace {

json5::value field(const SidecarEvent& e, const char* key) {
    return e.message ? mcp::jget(e.message->doc(), key) : json5::value();
}

std::string text(const SidecarEvent& e, const char* key) {
    const json5::value v = field(e, key);
    return v.is_string() ? v.get_c_str() : std::string();
}

std::int64_t integer(const json5::value& object, const char* key) {
    const json5::value v = mcp::jget(object, key);
    return v.is_number() ? static_cast<std::int64_t>(v.get<double>()) : 0;
}

std::string localTime(std::time_t t, const char* format) {
    std::tm local{};
    localtime_s(&local, &t);
    char buffer[64];
    std::strftime(buffer, sizeof(buffer), format, &local);
    return buffer;
}

// " ; resets Wed 03:59 (in 1 h 5 min)" or with "(passed)".
std::string resetPhrase(std::int64_t resetsAt, std::time_t now) {
    if (resetsAt <= 0) {
        return "";
    }
    std::string line = "; resets " + localTime(static_cast<std::time_t>(resetsAt), "%a %H:%M");
    const std::int64_t minutes = (resetsAt - static_cast<std::int64_t>(now)) / 60;
    if (minutes > 0) {
        line += " (in " + (minutes >= 60 * 24 ? std::to_string(minutes / (60 * 24)) + " d " : std::string()) +
                std::to_string((minutes / 60) % 24) + " h " + std::to_string(minutes % 60) + " min)";
    } else {
        line += " (passed)";
    }
    return line;
}

std::string percentText(double percent) {
    return std::to_string(static_cast<int>(percent + 0.5)) + "%";
}

std::string tokensLine(const UsageTracker::Tokens& t) {
    return std::to_string(t.turns) + (t.turns == 1 ? " turn" : " turns") + "; tokens: input " + groupDigits(t.input) +
           ", output " + groupDigits(t.output) + ", cache read " + groupDigits(t.cacheRead) + ", cache write " +
           groupDigits(t.cacheWrite);
}

std::string costLine(const UsageTracker::Tokens& t) {
    if (!t.hasCost) {
        return "not reported";
    }
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "$%.4f", t.costUsd);
    return buffer;
}

} // namespace

std::string groupDigits(std::int64_t n) {
    std::string digits = std::to_string(n < 0 ? -n : n);
    for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3) {
        digits.insert(static_cast<std::size_t>(i), ",");
    }
    return n < 0 ? "-" + digits : digits;
}

std::string UsageTracker::windowName(const std::string& window) {
    if (window == "five_hour") {
        return "5-hour";
    }
    if (window == "seven_day") {
        return "weekly";
    }
    if (window == "seven_day_opus") {
        return "weekly (Opus)";
    }
    if (window == "seven_day_sonnet") {
        return "weekly (Sonnet)";
    }
    if (window == "overage") {
        return "pay-as-you-go";
    }
    return window.empty() ? "usage" : window;
}

void UsageTracker::onEvent(const SidecarEvent& e, std::time_t now) {
    if (e.type == "rateLimit" || e.type == "limitReached") {
        const std::string window = text(e, "window");
        if (!window.empty()) {
            Window& w = windows_[window];
            w.status = e.type == "limitReached" ? "rejected" : text(e, "status");
            const json5::value used = field(e, "utilization");
            if (used.is_number()) {
                w.utilization = used.get<double>();
            }
            const json5::value resets = field(e, "resetsAt");
            if (resets.is_number()) {
                w.resetsAt = static_cast<std::int64_t>(resets.get<double>());
            }
            w.seen = now;
        }
        if (!text(e, "overageStatus").empty()) {
            overage_ = text(e, "overageStatus");
        }
    } else if (e.type == "account") {
        account_ = text(e, "auth") == "apiKey" ? "API key" : "subscription";
    } else if (e.type == "started") {
        // A new engine run (the engine's cost total starts again): what this session used so far moves to earlier_.
        add(earlier_, minus(conversation_, base_));
        base_ = conversation_;
    } else if (e.type == "turnEnd") {
        // usage is the turn's own; the cost is the engine's running total for the conversation.
        const json5::value usage = field(e, "usage");
        conversation_.input += integer(usage, "input_tokens");
        conversation_.output += integer(usage, "output_tokens");
        conversation_.cacheRead += integer(usage, "cache_read_input_tokens");
        conversation_.cacheWrite += integer(usage, "cache_creation_input_tokens");
        conversation_.turns += 1;
        const json5::value cost = field(e, "costUsdEstimate");
        if (cost.is_number()) {
            conversation_.costUsd = base_.costUsd + cost.get<double>();
            conversation_.hasCost = true;
        }
    }
}

UsageTracker::Tokens UsageTracker::minus(const Tokens& a, const Tokens& b) {
    Tokens d;
    d.input = a.input - b.input;
    d.output = a.output - b.output;
    d.cacheRead = a.cacheRead - b.cacheRead;
    d.cacheWrite = a.cacheWrite - b.cacheWrite;
    d.turns = a.turns - b.turns;
    d.costUsd = a.costUsd - b.costUsd;
    d.hasCost = a.hasCost && d.turns > 0;
    return d;
}

void UsageTracker::add(Tokens& to, const Tokens& more) {
    to.input += more.input;
    to.output += more.output;
    to.cacheRead += more.cacheRead;
    to.cacheWrite += more.cacheWrite;
    to.turns += more.turns;
    to.costUsd += more.costUsd;
    to.hasCost = to.hasCost || more.hasCost;
}

void UsageTracker::openConversation(const Tokens& stored) {
    add(earlier_, minus(conversation_, base_));
    conversation_ = stored;
    base_ = stored;
}

UsageTracker::Tokens UsageTracker::session() const {
    Tokens all = earlier_;
    add(all, minus(conversation_, base_));
    return all;
}

void UsageTracker::setAccountUsage(const AccountUsage& usage, std::time_t now) {
    accountUsage_ = usage;
    accountFetched_ = now;
    accountError_.clear();
}

void UsageTracker::setAccountError(const std::string& error, std::time_t now) {
    accountError_ = error;
    accountErrorAt_ = now;
}

std::string UsageTracker::sessionUse() const {
    for (const AccountUsage::Limit& l : accountUsage_.limits) {
        if (l.label.rfind("Current session", 0) == 0 && l.percent >= 0.0) {
            return "5-hour " + percentText(l.percent);
        }
    }
    return "";
}

UsageTracker::Readout UsageTracker::readout(std::time_t now) const {
    double percent = -1.0;
    std::int64_t resetsAt = 0;
    std::time_t seen = 0;
    bool alarm = false;
    for (const AccountUsage::Limit& l : accountUsage_.limits) {
        if (l.label.rfind("Current session", 0) == 0 && l.percent >= 0.0) {
            percent = l.percent;
            resetsAt = l.resetsAt;
            seen = accountFetched_;
            alarm = l.severity == "critical";
            break;
        }
    }
    const auto found = windows_.find("five_hour");
    if (found != windows_.end() && found->second.seen >= seen) {
        const Window& w = found->second;
        const bool rejected = w.status == "rejected";
        if (w.utilization >= 0.0 || rejected) {
            percent = rejected ? 100.0 : w.utilization * 100.0;
            resetsAt = w.resetsAt;
            seen = w.seen;
            alarm = rejected || w.status == "allowed_warning";
        }
    }
    Readout out;
    if (percent < 0.0) {
        out.text = "Usage";
        out.tooltip = "Claude usage: not read yet. Click to read it from your account.";
        return out;
    }
    if (resetsAt > 0 && resetsAt <= static_cast<std::int64_t>(now)) {
        out.text = "Usage";
        out.tooltip = "Claude usage: the 5-hour limit has reset since it was read at " + localTime(seen, "%H:%M") + ". Click to read it again.";
        return out;
    }
    out.text = "5h " + percentText(percent);
    out.tooltip = "Claude usage: " + percentText(percent) + " of the 5-hour limit" + resetPhrase(resetsAt, now) + "; as of " +
                  localTime(seen, "%H:%M");
    out.alarm = alarm;
    return out;
}

std::string UsageTracker::report(std::time_t now) const {
    std::string out;
    out += "Account: ";
    out += account_.empty() ? (accountFetched_ != 0 ? "your Claude Code login (subscription)" : "not known yet (Claude has not started)")
                            : account_ == "API key" ? "an API key (billed to that API account)"
                                                    : "your Claude Code login (subscription)";
    out += "\n\nYour account (the numbers claude.ai shows";
    if (accountFetched_ != 0) {
        out += ", as of " + localTime(accountFetched_, "%H:%M:%S") + ")\n";
        for (const AccountUsage::Limit& l : accountUsage_.limits) {
            std::string line = "  " + l.label + ": " + (l.percent >= 0.0 ? percentText(l.percent) + " used" : "not given");
            if (l.severity == "critical") {
                line += "  NEAR THE LIMIT";
            } else if (l.severity == "warning") {
                line += "  (getting close)";
            }
            out += line + resetPhrase(l.resetsAt, now) + "\n";
        }
        if (accountUsage_.limits.empty()) {
            out += "  No limits in the account's answer.\n";
        }
        out += "  Usage credits (pay-as-you-go): ";
        if (!accountUsage_.creditsKnown) {
            out += "not given";
        } else if (accountUsage_.creditsEnabled) {
            out += "ON for your account - use past the plan limits can be billed";
        } else {
            out += "OFF for your account - nothing is billed past the plan limits";
        }
        out += accountUsage_.creditsUsed.empty() ? "\n" : " (used " + accountUsage_.creditsUsed + ")\n";
        if (!accountUsage_.weekShares.empty()) {
            out += "  This week by product:";
            for (std::size_t i = 0; i < accountUsage_.weekShares.size(); ++i) {
                out += (i == 0 ? " " : ", ") + accountUsage_.weekShares[i].name + " " +
                       std::to_string(accountUsage_.weekShares[i].percent) + "%";
            }
            out += "\n";
        }
    } else {
        out += ")\n  Not read yet: Refresh from account reads it.\n";
    }
    if (!accountError_.empty() && accountErrorAt_ >= accountFetched_) {
        out += "  Last refresh failed at " + localTime(accountErrorAt_, "%H:%M:%S") + ": " + accountError_ + "\n";
    }

    out += "\nReported by Claude during turns\n";
    bool any = false;
    for (const auto& [name, w] : windows_) {
        if (name == "overage") {
            continue;
        }
        any = true;
        std::string line = "  " + windowName(name) + ": ";
        line += w.utilization >= 0.0 ? std::to_string(static_cast<int>(w.utilization * 100.0 + 0.5)) + "% used"
                                     : std::string("use not reported");
        if (w.status == "rejected") {
            line += "  LIMIT REACHED";
        } else if (w.status == "allowed_warning") {
            line += "  (nearing the limit)";
        }
        line += resetPhrase(w.resetsAt, now);

        line += "; as of " + localTime(w.seen, "%H:%M");
        out += line + "\n";
    }
    if (!any) {
        out += "  None reported yet. Claude reports a limit window when its state changes (for example when you near\n"
               "  a limit), not with every reply, so a window appears here after the first such report.\n";
    }

    out += "\nPay-as-you-go: ";
    if (overage_.empty()) {
        out += "not reported";
    } else if (overage_ == "allowed" || overage_ == "allowed_warning") {
        out += "ON (your account reports it). This panel still stops at a limit.";
    } else {
        out += "off (" + overage_ + ")";
    }

    out += "\n\nThis conversation: " + tokensLine(conversation_);
    const Tokens all = session();
    out += "\nThis IDE session:  " + tokensLine(all);
    out += "\n\nCost estimate at API prices (an estimate, not a bill";
    out += account_ == "subscription" ? "; your subscription covers this use" : "";
    out += "):\n  this conversation " + costLine(conversation_) + ", this IDE session " + costLine(all) + "\n";
    return out;
}

} // namespace claudepanel
