#include "Inventory/FactoryInventoryComponent.h"

UFactoryInventoryComponent::UFactoryInventoryComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
}

bool UFactoryInventoryComponent::IsValidSlot(EFactoryInventorySlot Slot)
{
	return Slot == EFactoryInventorySlot::Input || Slot == EFactoryInventorySlot::Output;
}

const TMap<FName, int32>& UFactoryInventoryComponent::GetStorage(EFactoryInventorySlot Slot) const
{
	return Slot == EFactoryInventorySlot::Input ? InputItems : OutputItems;
}

TMap<FName, int32>& UFactoryInventoryComponent::GetMutableStorage(EFactoryInventorySlot Slot)
{
	return Slot == EFactoryInventorySlot::Input ? InputItems : OutputItems;
}

int32 UFactoryInventoryComponent::GetQuantity(EFactoryInventorySlot Slot, FName ItemId) const
{
	if (!IsValidSlot(Slot) || ItemId.IsNone())
	{
		OperationLog.Fail(this, TEXT("GetQuantity"), TEXT("Invalid slot or empty item ID."), FString::Printf(TEXT("Slot=%d Item=%s"), int32(Slot), *ItemId.ToString()));
		return 0;
	}
	OperationLog.Succeed(TEXT("GetQuantity"));
	return GetStorage(Slot).FindRef(ItemId);
}

int32 UFactoryInventoryComponent::GetCapacity(EFactoryInventorySlot Slot, FName ItemId) const
{
	if (!IsValidSlot(Slot) || ItemId.IsNone())
	{
		OperationLog.Fail(this, TEXT("GetCapacity"), TEXT("Invalid slot or empty item ID."), FString::Printf(TEXT("Slot=%d Item=%s"), int32(Slot), *ItemId.ToString()));
		return 0;
	}
	OperationLog.Succeed(TEXT("GetCapacity"));
	const auto& Capacities = Slot == EFactoryInventorySlot::Input ? InputCapacities : OutputCapacities;
	return FMath::Max(0, Capacities.FindRef(ItemId));
}

int32 UFactoryInventoryComponent::GetFreeSpace(EFactoryInventorySlot Slot, FName ItemId) const
{
	const int32 Space = FMath::Max(0, GetCapacity(Slot, ItemId) - GetQuantity(Slot, ItemId));
	return Slot == EFactoryInventorySlot::Input ? FMath::Max(0, Space - ReservedByItem.FindRef(ItemId)) : Space;
}

int32 UFactoryInventoryComponent::GetReservedQuantity(FName ItemId) const
{
	if (ItemId.IsNone())
	{
		OperationLog.Fail(this, TEXT("GetReservedQuantity"), TEXT("Item ID is None."));
		return 0;
	}
	OperationLog.Succeed(TEXT("GetReservedQuantity"));
	return ReservedByItem.FindRef(ItemId);
}

int32 UFactoryInventoryComponent::GetReservableSpace(FName ItemId) const
{
	return GetFreeSpace(EFactoryInventorySlot::Input, ItemId);
}

bool UFactoryInventoryComponent::TryReserveIncoming(FName ItemId, int32 RequestedQuantity, FGuid& OutReservationId, int32& OutReservedQuantity)
{
	if (!ReserveIncomingInternal(ItemId, RequestedQuantity, OutReservationId, OutReservedQuantity)) return false;
	OnInventoryChanged.Broadcast(TArray<FFactoryInventoryChange>{ { EFactoryInventorySlot::Input, ItemId } });
	return true;
}

bool UFactoryInventoryComponent::ReserveIncomingInternal(FName ItemId, int32 RequestedQuantity, FGuid& OutReservationId, int32& OutReservedQuantity)
{
	OutReservationId.Invalidate();
	OutReservedQuantity = 0;
	if (ItemId.IsNone() || RequestedQuantity <= 0)
	{
		return OperationLog.Fail(this, TEXT("TryReserveIncoming"), TEXT("Empty item ID or non-positive request."),
			FString::Printf(TEXT("Item=%s Requested=%d"), *ItemId.ToString(), RequestedQuantity));
	}
	const int32 Amount = FMath::Min(RequestedQuantity, GetReservableSpace(ItemId));
	if (Amount == 0)
	{
		return OperationLog.Fail(this, TEXT("TryReserveIncoming"), TEXT("No unreserved input space for ") + ItemId.ToString(),
			FString::Printf(TEXT("Requested=%d"), RequestedQuantity), EFactoryLogLevel::Verbose);
	}
	OperationLog.Succeed(TEXT("TryReserveIncoming"));
	OutReservationId = FGuid::NewGuid();
	OutReservedQuantity = Amount;
	FFactoryItemAmount& Entry = IncomingReservations.Add(OutReservationId);
	Entry.ItemId = ItemId;
	Entry.Quantity = Amount;
	ReservedByItem.FindOrAdd(ItemId) += Amount;
	UE_LOG(LogFactoryGame, Verbose, TEXT("Incoming reserved [Inventory=%s Id=%s Item=%s Requested=%d Reserved=%d]"),
		*GetPathName(), *OutReservationId.ToString(), *ItemId.ToString(), RequestedQuantity, Amount);
	return true;
}

bool UFactoryInventoryComponent::CancelReservation(FGuid ReservationId)
{
	return ResolveReservation(ReservationId, false);
}

bool UFactoryInventoryComponent::CompleteReservation(FGuid ReservationId)
{
	return ResolveReservation(ReservationId, true);
}

bool UFactoryInventoryComponent::ResolveReservation(FGuid ReservationId, bool bDeliver)
{
	const FName Operation = bDeliver ? TEXT("CompleteReservation") : TEXT("CancelReservation");
	FFactoryItemAmount Entry;
	if (!IncomingReservations.RemoveAndCopyValue(ReservationId, Entry))
	{
		return OperationLog.Fail(this, Operation, TEXT("Unknown or already resolved reservation."), ReservationId.ToString());
	}
	OperationLog.Succeed(Operation);
	int32& Reserved = ReservedByItem.FindChecked(Entry.ItemId);
	Reserved -= Entry.Quantity;
	if (Reserved == 0) ReservedByItem.Remove(Entry.ItemId);
	// 예약 시 실제 수량과 예약량의 합을 제한하므로 한도가 낮아져도 전량을 안전하게 전환할 수 있다.
	if (bDeliver) InputItems.FindOrAdd(Entry.ItemId) += Entry.Quantity;
	UE_LOG(LogFactoryGame, Verbose, TEXT("%s succeeded [Inventory=%s Id=%s Item=%s Quantity=%d]"),
		*Operation.ToString(), *GetPathName(), *ReservationId.ToString(), *Entry.ItemId.ToString(), Entry.Quantity);
	OnInventoryChanged.Broadcast(TArray<FFactoryInventoryChange>{ { EFactoryInventorySlot::Input, Entry.ItemId } });
	return true;
}

TArray<FFactoryItemAmount> UFactoryInventoryComponent::GetItems(EFactoryInventorySlot Slot) const
{
	TArray<FFactoryItemAmount> Result;
	if (!IsValidSlot(Slot))
	{
		OperationLog.Fail(this, TEXT("GetItems"), TEXT("Invalid inventory slot."), FString::Printf(TEXT("Slot=%d"), int32(Slot)));
		return Result;
	}
	OperationLog.Succeed(TEXT("GetItems"));
	for (const auto& Pair : GetStorage(Slot))
	{
		FFactoryItemAmount Item;
		Item.ItemId = Pair.Key;
		Item.Quantity = Pair.Value;
		Result.Add(Item);
	}
	Result.Sort([](const FFactoryItemAmount& A, const FFactoryItemAmount& B)
	{
		return A.ItemId.LexicalLess(B.ItemId);
	});
	return Result;
}

bool UFactoryInventoryComponent::AggregateItems(const TArray<FFactoryItemAmount>& Items, TMap<FName, int32>& OutTotals) const
{
	OutTotals.Reset();
	for (const FFactoryItemAmount& Item : Items)
	{
		if (Item.ItemId.IsNone() || Item.Quantity <= 0)
		{
			return OperationLog.Fail(this, TEXT("AggregateItems"), TEXT("Empty item ID or non-positive quantity."), FString::Printf(TEXT("Item=%s Quantity=%d"), *Item.ItemId.ToString(), Item.Quantity));
		}
		const int64 Total = int64(OutTotals.FindRef(Item.ItemId)) + Item.Quantity;
		if (Total > MAX_int32)
		{
			return OperationLog.Fail(this, TEXT("AggregateItems"), TEXT("Combined quantity exceeds int32 range."), FString::Printf(TEXT("Item=%s Total=%lld"), *Item.ItemId.ToString(), Total));
		}
		OutTotals.Add(Item.ItemId, int32(Total));
	}
	OperationLog.Succeed(TEXT("AggregateItems"));
	return true;
}

bool UFactoryInventoryComponent::HasItems(EFactoryInventorySlot Slot, const TArray<FFactoryItemAmount>& Items) const
{
	TMap<FName, int32> Totals;
	if (!IsValidSlot(Slot))
	{
		return OperationLog.Fail(this, TEXT("HasItems"), TEXT("Invalid inventory slot."), FString::Printf(TEXT("Slot=%d"), int32(Slot)));
	}
	if (!AggregateItems(Items, Totals)) return false;
	for (const auto& Pair : Totals)
	{
		if (GetQuantity(Slot, Pair.Key) < Pair.Value)
		{
			return OperationLog.Fail(this, TEXT("HasItems"), TEXT("Insufficient inventory for item ") + Pair.Key.ToString(), FString::Printf(TEXT("Slot=%d Required=%d Available=%d"), int32(Slot), Pair.Value, GetQuantity(Slot, Pair.Key)), EFactoryLogLevel::Verbose);
		}
	}
	OperationLog.Succeed(TEXT("HasItems"));
	return true;
}

bool UFactoryInventoryComponent::SetCapacity(EFactoryInventorySlot Slot, FName ItemId, int32 Capacity)
{
	if (!IsValidSlot(Slot) || ItemId.IsNone() || Capacity < 0)
	{
		return OperationLog.Fail(this, TEXT("SetCapacity"), TEXT("Invalid slot, empty item ID or negative capacity."), FString::Printf(TEXT("Slot=%d Item=%s Capacity=%d"), int32(Slot), *ItemId.ToString(), Capacity));
	}
	OperationLog.Succeed(TEXT("SetCapacity"));
	auto& Capacities = Slot == EFactoryInventorySlot::Input ? InputCapacities : OutputCapacities;
	if (Capacities.FindRef(ItemId) != Capacity)
	{
		Capacities.Add(ItemId, Capacity);
		UE_LOG(LogFactoryGame, Log, TEXT("Inventory capacity changed [Context=%s Slot=%d Item=%s Capacity=%d]"), *GetPathName(), int32(Slot), *ItemId.ToString(), Capacity);
		OnInventoryChanged.Broadcast(TArray<FFactoryInventoryChange>{ { Slot, ItemId } });
	}
	return true;
}

int32 UFactoryInventoryComponent::AddItems(EFactoryInventorySlot Slot, FName ItemId, int32 Quantity)
{
	if (!IsValidSlot(Slot) || ItemId.IsNone() || Quantity <= 0)
	{
		OperationLog.Fail(this, TEXT("AddItems"), TEXT("Invalid slot, empty item ID or non-positive quantity."), FString::Printf(TEXT("Slot=%d Item=%s Quantity=%d"), int32(Slot), *ItemId.ToString(), Quantity));
		return 0;
	}
	const int32 Added = FMath::Min(Quantity, GetFreeSpace(Slot, ItemId));
	if (Added < Quantity)
	{
		OperationLog.Fail(this, TEXT("AddItems"), TEXT("Insufficient storage space."), FString::Printf(TEXT("Slot=%d Item=%s Requested=%d Actual=%d"), int32(Slot), *ItemId.ToString(), Quantity, Added), EFactoryLogLevel::Verbose);
	}
	else
	{
		OperationLog.Succeed(TEXT("AddItems"));
	}
	if (Added > 0)
	{
		GetMutableStorage(Slot).FindOrAdd(ItemId) += Added;
		OnInventoryChanged.Broadcast(TArray<FFactoryInventoryChange>{ { Slot, ItemId } });
	}
	return Added;
}

int32 UFactoryInventoryComponent::RemoveItems(EFactoryInventorySlot Slot, FName ItemId, int32 Quantity)
{
	if (!IsValidSlot(Slot) || ItemId.IsNone() || Quantity <= 0)
	{
		OperationLog.Fail(this, TEXT("RemoveItems"), TEXT("Invalid slot, empty item ID or non-positive quantity."), FString::Printf(TEXT("Slot=%d Item=%s Quantity=%d"), int32(Slot), *ItemId.ToString(), Quantity));
		return 0;
	}
	const int32 Removed = FMath::Min(Quantity, GetQuantity(Slot, ItemId));
	if (Removed < Quantity)
	{
		OperationLog.Fail(this, TEXT("RemoveItems"), TEXT("Insufficient stock."), FString::Printf(TEXT("Slot=%d Item=%s Requested=%d Actual=%d"), int32(Slot), *ItemId.ToString(), Quantity, Removed), EFactoryLogLevel::Verbose);
	}
	else
	{
		OperationLog.Succeed(TEXT("RemoveItems"));
	}
	if (Removed > 0)
	{
		auto& Storage = GetMutableStorage(Slot);
		int32& Remaining = Storage.FindChecked(ItemId);
		Remaining -= Removed;
		if (Remaining == 0) Storage.Remove(ItemId);
		OnInventoryChanged.Broadcast(TArray<FFactoryInventoryChange>{ { Slot, ItemId } });
	}
	return Removed;
}

bool UFactoryInventoryComponent::TryConsumeItems(EFactoryInventorySlot Slot, const TArray<FFactoryItemAmount>& Items)
{
	TMap<FName, int32> Totals;
	if (!IsValidSlot(Slot))
	{
		return OperationLog.Fail(this, TEXT("TryConsumeItems"), TEXT("Invalid inventory slot."), FString::Printf(TEXT("Slot=%d"), int32(Slot)));
	}
	if (!AggregateItems(Items, Totals)) return false;
	for (const auto& Pair : Totals)
	{
		if (GetQuantity(Slot, Pair.Key) < Pair.Value)
		{
			return OperationLog.Fail(this, TEXT("TryConsumeItems"), TEXT("Insufficient inventory for item ") + Pair.Key.ToString(), FString::Printf(TEXT("Slot=%d Required=%d Available=%d"), int32(Slot), Pair.Value, GetQuantity(Slot, Pair.Key)), EFactoryLogLevel::Verbose);
		}
	}
	auto& Storage = GetMutableStorage(Slot);
	for (const auto& Pair : Totals)
	{
		int32& Remaining = Storage.FindChecked(Pair.Key);
		Remaining -= Pair.Value;
		if (Remaining == 0) Storage.Remove(Pair.Key);
	}
	// 모든 재료의 차감이 끝난 뒤 한 번만 통지한다.
	if (!Totals.IsEmpty())
	{
		TArray<FFactoryInventoryChange> ChangedItems;
		ChangedItems.Reserve(Totals.Num());
		for (const auto& Pair : Totals)
		{
			ChangedItems.Add({ Slot, Pair.Key });
		}
		ChangedItems.Sort([](const FFactoryInventoryChange& A, const FFactoryInventoryChange& B)
		{
			return A.ItemId.LexicalLess(B.ItemId);
		});
		OnInventoryChanged.Broadcast(ChangedItems);
	}
	OperationLog.Succeed(TEXT("TryConsumeItems"));
	return true;
}
