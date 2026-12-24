#include "graphics/picture/control/stagedRows.h"

namespace Picture::Control {

namespace {
void ApplyOthers(const StagedRows& rows, const RowSetters& set) {
	if (rows.up) set.upscaler(rows.upscaler);
	if (rows.fg) set.framegen(rows.framegen);
	if (rows.mv) set.variant(rows.variant);
}
} // namespace

std::vector<LeftOut> LeaveOut(const Plan& plan, StagedRows* staged) {
	std::vector<LeftOut> out;
	const auto           check = [&](bool* is_staged, RowKey row, int option) {
		const auto& options = plan.Row(row).options;
		if (!*is_staged || option < 0 || option >= static_cast<int>(options.size()) || options[static_cast<size_t>(option)].ok) return;
		*is_staged = false;
		out.push_back({row, option, options[static_cast<size_t>(option)].reason});
	};
	check(&staged->up, RowKey::Upscaler, static_cast<int>(staged->upscaler));
	check(&staged->fg, RowKey::FrameGen, static_cast<int>(staged->framegen));
	check(&staged->mv, RowKey::MakoVariant, OptionIndex(RowKey::MakoVariant, MakoVariant::Value(staged->variant)));
	return out;
}

void Apply(const StagedRows& rows, const RowSetters& set) {
	if (rows.rr) set.render(rows.render);
	ApplyOthers(rows, set);
}
void Revert(const StagedRows& before, const RowSetters& set) {
	ApplyOthers(before, set);
	if (before.rr) set.render(before.render);
}

} // namespace Picture::Control
