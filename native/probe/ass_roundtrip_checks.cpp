// Standalone C API regression probe. Link against the same core as core_cli,
// using this translation unit instead of its main. No device files needed.
#include "agi_core_c_api.h"

#include <cstdio>
#include <memory>
#include <string>

namespace {
using Doc = std::unique_ptr<agi_doc, decltype(&agi_doc_free)>;
Doc load(std::string const &script) {
	return Doc(agi_doc_load(script.data(), script.size(), "input.ASS"), agi_doc_free);
}

std::string save(agi_doc *doc) {
	std::unique_ptr<char, decltype(&agi_string_free)> text(agi_doc_serialize(doc, "untitled.ass"), agi_string_free);
	return text ? text.get() : "";
}
}

#define CHECK(expr) do { if (!(expr)) { \
	std::fprintf(stderr, "FAIL line %d: %s: %s\n", __LINE__, #expr, agi_last_error()); return 1; \
} } while (false)

int main() {
	Doc fresh(agi_doc_new(), agi_doc_free);
	agi_line line{};
	CHECK(fresh && agi_doc_line_count(fresh.get()) == 1);
	CHECK(agi_doc_line_get(fresh.get(), 0, &line) == AGI_OK);
	CHECK(line.start_ms == 0 && line.end_ms == 5000 && std::string(line.text).empty());

	auto empty = load("\xEF\xBB\xBF[Events]\r\n");
	CHECK(empty && agi_doc_line_count(empty.get()) == 0);
	auto reopened = load(save(empty.get()));
	CHECK(reopened && agi_doc_line_count(reopened.get()) == 0);

	std::string script = "\xEF\xBB\xBF[Script Info]\r\nTitle: 测试🎬\r\nScriptType: v4.00+\r\n"
		"[Aegisub Project Garbage]\r\nVideo File: /private/video.mp4\r\n"
		"[V4+ Styles]\r\nStyle: Default,Arial,20,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,"
		"0,0,0,0,100,100,0,0,1,2,2,2,10,10,10,1\r\n[Events]\r\n"
		"Comment: 0,0:00:00.00,0:00:01.00,Default,,0,0,0,,{=1}备注\r\n";
	for (int i = 0; i < 10000; ++i)
		script += "Dialogue: 0,0:00:00.00,0:00:01.00,Default,,0,0,0,,字幕🎬  \r\n";
	script += "[Aegisub Extradata]\r\nData: 1,key,evalue\r\n[Fonts]\r\nfontname: test.ttf\r\n";
	script.append(80, '!'); // full final attachment line without newline
	auto source = load(script);
	CHECK(source && agi_doc_line_count(source.get()) == 10001);
	CHECK(agi_doc_line_get(source.get(), 0, &line) == AGI_OK && line.comment);
	const auto original_id = line.id;
	Doc snapshot(agi_doc_clone(source.get()), agi_doc_free);
	CHECK(snapshot && agi_doc_line_set_text(source.get(), 0, "changed") == AGI_OK);
	CHECK(agi_doc_line_get(snapshot.get(), 0, &line) == AGI_OK && line.id == original_id);
	CHECK(std::string(line.text) == "备注");
	const auto saved = save(snapshot.get());
	CHECK(saved.find("Title: 测试🎬") != std::string::npos);
	CHECK(saved.find("{=1}备注") != std::string::npos && saved.find("Data: 1,key,evalue") != std::string::npos);
	CHECK(saved.find("/private/") == std::string::npos);
	auto again = load(saved);
	CHECK(again && agi_doc_style_count(again.get()) == 1 && agi_doc_attachment_count(again.get()) == 1);
	CHECK(agi_doc_line_get(again.get(), 10000, &line) == AGI_OK && std::string(line.text) == "字幕🎬  ");
	CHECK(!load("not a script") && !load("[Events]\n\xFF"));
	CHECK(!load(std::string("[Events]\n") + char(0) + "bad"));
	CHECK(save(snapshot.get()) == saved);
	return 0;
}
