// Aegisub on OHOS -- minimal wxColour.
//
// Why this exists
// ---------------
// The subtitle core does not need wxWidgets, but the *audio timing controllers* do
// touch it: they carry a wxPen so the display can colour markers, and upstream's
// `to_wx(agi::Color)` converts through wxColour.  Rather than port wxWidgets, this
// provides just the value type those code paths actually use.
//
// The whole surface is: construct from 0-255 components, read them back, compare,
// and be copyable.  Nothing here draws anything -- the OHOS port renders markers with
// ArkUI, so a wxPen is only ever a description of a colour and a width.
//
// Alpha convention, which is a real trap: wxWidgets uses 0 = opaque, 255 =
// transparent, which is INVERTED with respect to agi::Color (0 = transparent, 255 =
// opaque).  Upstream converts with `255 - color.a`, and so do the helpers in
// compat.h.  Getting this backwards yields markers that are invisible rather than
// wrong-coloured, which is harder to notice.
#pragma once

#include <algorithm>
#include <cstdint>

class wxColour {
	std::uint8_t r_ = 0;
	std::uint8_t g_ = 0;
	std::uint8_t b_ = 0;
	std::uint8_t a_ = 255;   // wxWidgets: 255 is fully transparent

public:
	wxColour() = default;

	wxColour(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255)
	: r_(r), g_(g), b_(b), a_(a) { }

	/// Construct from a packed 0xRRGGBB value, which is how several upstream call
	/// sites spell their constants.
	explicit wxColour(unsigned long rgb)
	: r_(static_cast<std::uint8_t>((rgb >> 16) & 0xFF))
	, g_(static_cast<std::uint8_t>((rgb >> 8) & 0xFF))
	, b_(static_cast<std::uint8_t>(rgb & 0xFF)) { }

	std::uint8_t Red() const { return r_; }
	std::uint8_t Green() const { return g_; }
	std::uint8_t Blue() const { return b_; }
	std::uint8_t Alpha() const { return a_; }

	/// True when the colour cannot be seen at all.
	bool IsTransparent() const { return a_ == 255; }

	bool operator==(wxColour const &o) const {
		return r_ == o.r_ && g_ == o.g_ && b_ == o.b_ && a_ == o.a_;
	}
	bool operator!=(wxColour const &o) const { return !(*this == o); }

	/// A colour that is not the same as this one, for callers that need a distinct
	/// identity.  Uses the packed value as the identity so equality stays consistent
	/// with operator== for opaque colours.
	bool operator<(wxColour const &o) const {
		const unsigned long lhs = (static_cast<unsigned long>(r_) << 24)
		                        | (static_cast<unsigned long>(g_) << 16)
		                        | (static_cast<unsigned long>(b_) << 8)
		                        | a_;
		const unsigned long rhs = (static_cast<unsigned long>(o.r_) << 24)
		                        | (static_cast<unsigned long>(o.g_) << 16)
		                        | (static_cast<unsigned long>(o.b_) << 8)
		                        | o.a_;
		return lhs < rhs;
	}
};
