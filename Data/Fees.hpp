#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

#include "Json.hpp"
#include "String.hpp"
#include "Tools.hpp"

namespace Data
{
	// How a fee is charged. A wire value in every instrument header: never renumber. C# Data/Fees.cs.
	enum class FeeType : uint8_t
	{
		PerContract = 0,   // Rate is dollars per contract, whatever the contract quotes in
		BasisPoints = 1,   // Rate is basis points of the fill's dollar value (forex venues and their clearers)
	};

#pragma pack(push, 1)
	// One fee: how it is charged and its rate. Read per fill on the hot path. 9 bytes, packed: the header has room for three
	// (see Spec.md "Fees").
	struct Fee
	{
		double Rate = 0;                               // @0: dollars, or basis points; negative is a rebate
		Data::FeeType FeeType = Data::FeeType::PerContract;   // @8

		// One contract's fee at this fill, in dollars, given one contract's dollar value at the fill price.
		double GetCost(double contractValue) const
		{
			return FeeType == Data::FeeType::BasisPoints ? Rate * 0.0001 * std::fabs(contractValue) : Rate;
		}

		struct glaze
		{
			using T = Fee;
			static constexpr auto value = glz::object(
				"Rate", &T::Rate,
				"FeeType", &T::FeeType
			);
		};
	};
#pragma pack(pop)

	static_assert(sizeof(Fee) == 9 && offsetof(Fee, FeeType) == 8);
	static_assert(Tools::PlainOldData<Fee>);

	// What a product costs to trade: the whole of <server>/Fees/<exchange> <root>.fees, static JSON. The server reads it once, as
	// the product's first header is published, and stamps it on every header of that exchange and root (see Spec.md "Fees").
	// A fee object without "FeeType" is per contract.
	struct Fees
	{
		Tools::String8 Exchange;
		Tools::String8 Root;
		Fee ClearingFee;        // the clearing fee
		Fee ExchangeMakerFee;   // the exchange's fee when our order was the passive one
		Fee ExchangeTakerFee;   // the exchange's fee when our order took liquidity

		std::string ToString() const
		{
			return Tools::Json::Serialize(*this);
		}

		struct glaze
		{
			using T = Fees;
			static constexpr auto value = glz::object(
				"Exchange", &T::Exchange,
				"Root", &T::Root,
				"ClearingFee", &T::ClearingFee,
				"ExchangeMakerFee", &T::ExchangeMakerFee,
				"ExchangeTakerFee", &T::ExchangeTakerFee
			);
		};
	};
}
