#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Items/FactoryItemAmount.h"
#include "FactoryGameLog.h"
#include "FactoryInventoryComponent.generated.h"

/** 재료 입력과 완제품 출력을 서로 독립된 저장소로 구분한다. */
UENUM(BlueprintType)
enum class EFactoryInventorySlot : uint8
{
	Input,
	Output
};

/** 실제 수량, 예약량 또는 한도가 변경된 저장소와 품목을 식별한다. */
USTRUCT(BlueprintType)
struct PROJECT_FACTORY_API FFactoryInventoryChange
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "Factory|Inventory")
	EFactoryInventorySlot Slot = EFactoryInventorySlot::Input;

	UPROPERTY(BlueprintReadOnly, Category = "Factory|Inventory")
	FName ItemId = NAME_None;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnFactoryInventoryChanged, const TArray<FFactoryInventoryChange>&, ChangedItems);

/** 품목별 한도와 재고를 관리한다. 미설정 품목의 저장 한도는 0이다. */
UCLASS(ClassGroup = (Factory), meta = (BlueprintSpawnableComponent))
class PROJECT_FACTORY_API UFactoryInventoryComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UFactoryInventoryComponent();

	/** 변경 완료 후 품목 목록을 전달한다. 실제 수량·예약량·한도는 조회 함수로 읽는다. */
	UPROPERTY(BlueprintAssignable, Category = "Factory|Inventory")
	FOnFactoryInventoryChanged OnInventoryChanged;

	UFUNCTION(BlueprintPure, Category = "Factory|Inventory")
	int32 GetQuantity(EFactoryInventorySlot Slot, FName ItemId) const;

	UFUNCTION(BlueprintPure, Category = "Factory|Inventory")
	int32 GetCapacity(EFactoryInventorySlot Slot, FName ItemId) const;

	UFUNCTION(BlueprintPure, Category = "Factory|Inventory")
	int32 GetFreeSpace(EFactoryInventorySlot Slot, FName ItemId) const;

	/** 입력 저장소에 도착할 예정인 수량이다. 실제 재고에는 포함되지 않는다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Inventory|Incoming")
	int32 GetReservedQuantity(FName ItemId) const;

	/** 입력 저장소에서 기존 예약을 제외한 신규 입고 가능량이다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Inventory|Incoming")
	int32 GetReservableSpace(FName ItemId) const;

	/** 가능한 만큼 예약한다. 성공 시 실제 예약량만 출고하고 화물마다 예약 ID를 보관한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Inventory|Incoming")
	bool TryReserveIncoming(FName ItemId, int32 RequestedQuantity, FGuid& OutReservationId, int32& OutReservedQuantity);

	/** 실제 재고에 더하지 않고 해당 예약만 해제한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Inventory|Incoming")
	bool CancelReservation(FGuid ReservationId);

	/** 예약량 전부를 입력 재고로 전환한다. 예약 후 한도가 줄어도 초과분을 보존한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Inventory|Incoming")
	bool CompleteReservation(FGuid ReservationId);

	/** 실제 보관 중인 양만 반환한다. 반환된 배열 수정은 원본 재고에 영향을 주지 않는다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Inventory")
	TArray<FFactoryItemAmount> GetItems(EFactoryInventorySlot Slot) const;

	/** 같은 품목이 여러 번 나오면 합산한다. 빈 목록은 충족하며 잘못된 항목은 실패한다. */
	UFUNCTION(BlueprintPure, Category = "Factory|Inventory")
	bool HasItems(EFactoryInventorySlot Slot, const TArray<FFactoryItemAmount>& Items) const;

	/** 한도를 줄여도 기존 물품은 보존한다. 음수 한도와 빈 ID는 거부한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Inventory")
	bool SetCapacity(EFactoryInventorySlot Slot, FName ItemId, int32 Capacity);

	/** 공간 범위에서 추가하고 실제 추가량을 반환한다. 잘못된 요청은 0을 반환한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Inventory")
	int32 AddItems(EFactoryInventorySlot Slot, FName ItemId, int32 Quantity);

	/** 재고 범위에서 제거하고 실제 제거량을 반환한다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Inventory")
	int32 RemoveItems(EFactoryInventorySlot Slot, FName ItemId, int32 Quantity);

	/** 모든 재료가 있을 때만 한 번에 소비한다. 실패 시 어떤 재료도 차감하지 않는다. */
	UFUNCTION(BlueprintCallable, Category = "Factory|Inventory")
	bool TryConsumeItems(EFactoryInventorySlot Slot, const TArray<FFactoryItemAmount>& Items);

private:
	friend class UFactoryTransportSubsystem;
	// 운송 요청은 출고와 화물 등록까지 끝낸 뒤 양쪽에 변경을 알린다.
	bool ReserveIncomingInternal(FName ItemId, int32 RequestedQuantity, FGuid& OutReservationId, int32& OutReservedQuantity);
	// 운송 중인 화물과 함께 관리할 런타임 데이터다. 품목별 합계로 공간 조회 비용을 일정하게 유지한다.
	TMap<FGuid, FFactoryItemAmount> IncomingReservations;
	TMap<FName, int32> ReservedByItem;
	bool ResolveReservation(FGuid ReservationId, bool bDeliver);

	FFactoryOperationLog OperationLog;
	/** 자식 건물 블루프린트의 컴포넌트 기본값에서 품목별로 설정한다. */
	UPROPERTY(EditDefaultsOnly, Category = "Factory|Inventory", meta = (ClampMin = "0"))
	TMap<FName, int32> InputCapacities;

	UPROPERTY(EditDefaultsOnly, Category = "Factory|Inventory", meta = (ClampMin = "0"))
	TMap<FName, int32> OutputCapacities;

	/** 실제 저장 파일 직렬화는 저장 시스템에서 수행한다. */
	UPROPERTY(SaveGame)
	TMap<FName, int32> InputItems;

	UPROPERTY(SaveGame)
	TMap<FName, int32> OutputItems;

	static bool IsValidSlot(EFactoryInventorySlot Slot);
	bool AggregateItems(const TArray<FFactoryItemAmount>& Items, TMap<FName, int32>& OutTotals) const;
	const TMap<FName, int32>& GetStorage(EFactoryInventorySlot Slot) const;
	TMap<FName, int32>& GetMutableStorage(EFactoryInventorySlot Slot);
};
