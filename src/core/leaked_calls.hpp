// leaked_calls.hpp: tool calls a model wrote as text.
//
// Now and then a model writes its tool call in its own markup instead of the
// API's tool_calls, and the provider passes it on as plain text: DeepSeek's
// DSML (<｜DSML｜function_calls> <｜DSML｜invoke name="..."> ...), DeepSeek's
// older <｜tool▁calls▁begin｜> form, and <tool_call>{json}</tool_call>. The
// turn would end with that markup as the answer. LeakFilter keeps it off the
// screen while the text streams in; extract_leaked_calls turns it into tool
// calls the agent runs.
#pragma once
#include <string>
#include <vector>

#include "llm.hpp"

namespace oc::llm {

class LeakFilter {
public:
    // A piece of streamed text: returns what can be shown now. Markup, and
    // a '<' at the end that may start some, is held back.
    std::string feed(const std::string& delta);
    // The end of the stream: what was held back.
    std::string flush();
    // Markup was seen (the text from there on was held back).
    bool saw_markup() const { return in_markup_; }

private:
    std::string all_;
    size_t shown_ = 0;
    bool in_markup_ = false;
};

// Where markup starts in text, or npos.
size_t leaked_markup_start(const std::string& text);

// Finds the calls in text. On success, text keeps the rest (the markup
// taken out, ends trimmed) and calls holds them. Only names in tools count
// (any name when tools is empty); a call cut off before its end is dropped.
bool extract_leaked_calls(std::string& text, std::vector<ToolCall>& calls, const std::vector<ToolSpec>& tools);

}  // namespace oc::llm
