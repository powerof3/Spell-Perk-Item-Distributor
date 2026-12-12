#include "Helpers.h"
#include "OutfitManager.h"

namespace Outfits
{
	namespace
	{
		/// Actors whose 3D a QueuedCharacter task running on this thread loads in the background.
		thread_local std::vector<RE::ActorHandle> loadedInBackground;
		thread_local std::uint32_t                queuedCharacterRuns = 0;
	}

	//RE::BSEventNotifyControl Manager::ProcessEvent(const RE::TESContainerChangedEvent* event, RE::BSTEventSource<RE::TESContainerChangedEvent>*)
	//{
	//	if (event) {
	//		auto fromID = event->oldContainer;
	//		auto toID = event->newContainer;
	//		auto itemID = event->baseObj;
	//		auto count = event->itemCount;

	//		if (const auto item = RE::TESForm::LookupByID<RE::TESBoundObject>(itemID)) {
	//			if (const auto from = RE::TESForm::LookupByID<RE::TESObjectREFR>(fromID); from) {
	//				if (const auto fromActor = from->As<RE::Actor>()) {
	//					if (const auto to = RE::TESForm::LookupByID<RE::TESObjectREFR>(toID); to) {
	//						if (const auto toActor = to->As<RE::Actor>()) {
	//							logger::info("[🎒] {} took {} {} from {}", *toActor, count, *item, *fromActor);
	//						} else {
	//							logger::info("[🎒] {} put {} {} to {}", *fromActor, count, *item, *to);
	//						}
	//					} else {
	//						logger::info("[🎒] {} dropped {} {}", *fromActor, count, *item);
	//					}
	//				} else {  // from is inanimate container
	//					if (const auto to = RE::TESForm::LookupByID<RE::TESObjectREFR>(toID); to) {
	//						if (const auto toActor = to->As<RE::Actor>()) {
	//							logger::info("[🎒] {} took {} {} from {}", *toActor, count, *item, *from);
	//						} else {
	//							//logger::info("[INVENTORY] {} {} transfered from {} to {}", count, *item, *from, *to);
	//						}
	//					} else {
	//						//logger::info("[INVENTORY] {} {} removed from {}", count, *item, *from);
	//					}
	//				}
	//			} else {  // From is none
	//				if (const auto to = RE::TESForm::LookupByID<RE::TESObjectREFR>(toID); to) {
	//					if (const auto toActor = to->As<RE::Actor>()) {
	//						logger::info("[🎒] {} picked up {} {}", *toActor, count, *item);
	//					} else {
	//						//logger::info("[INVENTORY] {} {} transfered to {}", count, *item, *to);
	//					}
	//				} else {
	//					//logger::info("[INVENTORY] {} {} materialized out of nowhere and vanished without a trace.", count, *item);
	//				}
	//			}
	//		}
	//	}

	//	return RE::BSEventNotifyControl::kContinue;
	//}

	RE::NiAVObject* Manager::ProcessLoad3D(RE::Actor* actor, bool isBackgroundLoading, std::function<RE::NiAVObject*()> funcCall)
	{
		if (!isLoadingGame) {
			if (isBackgroundLoading) {
				const auto handle = actor->GetHandle();
				if (queuedCharacterRuns > 0) {
					// The model is being built on this loader thread, and the game keeps reading the actor's inventory here
					// until its loading task is done. Changing the outfit on the main thread meanwhile can leave a mesh of the
					// old outfit in a slot that already holds the new item, so the change waits for ProcessQueuedCharacterRun.
					loadedInBackground.push_back(handle);
				} else {
					QueueOutfitApply(handle);
				}
			} else {
				if (const auto outfit = ResolveWornOutfit(actor, false); outfit) {
					ApplyOutfit(actor, outfit->distributed);
				}
			}
		}

		return funcCall();
	}

	void Manager::QueueOutfitApply(RE::ActorHandle handle)
	{
		SKSE::GetTaskInterface()->AddTask([handle]() {
			if (const auto actorPtr = handle.get()) {
				const auto manager = GetSingleton();
				if (const auto outfit = manager->ResolveWornOutfit(actorPtr.get(), false); outfit) {
					manager->ApplyOutfit(actorPtr.get(), outfit->distributed, true);
				}
			}
		});
	}

	bool Manager::ProcessQueuedCharacterRun(std::function<bool()> funcCall)
	{
		const auto first = loadedInBackground.size();
		++queuedCharacterRuns;
		const auto result = funcCall();
		--queuedCharacterRuns;
		for (auto i = first; i < loadedInBackground.size(); ++i) {
			QueueOutfitApply(loadedInBackground[i]);
		}
		loadedInBackground.resize(first);
		return result;
	}

	bool Manager::ProcessResetReference(RE::Actor* actor, std::function<bool()> funcCall)
	{
		logger::info("[🧥] Recycling {}", *actor);
		RevertOutfit(actor);
		pendingReplacements.erase(actor->formID);
		processedActors.erase(actor->formID);
		return funcCall();
	}

	void Manager::ProcessResetInventory(RE::Actor* actor, std::function<void()> funcCall)
	{
		logger::info("[🧥] Resetting inventory of {}", *actor);
		if (auto npc = actor->GetActorBase(); npc) {
			if (npc->defaultOutfit) {
				if (auto worn = GetWornOutfit(actor); worn && worn->distributed) {
					auto old = npc->defaultOutfit;
					npc->defaultOutfit = worn->distributed;
					funcCall();
					npc->defaultOutfit = old;
					return;
				}
			}
		}
		funcCall();
	}

	// Utility functions for ProcessUpdateWornGear.
	namespace utils
	{
		RE::InventoryEntryData* GetObjectInSlot(RE::Actor* actor, int slotIndex)
		{
			assert(REL::Module::IsAE());
			using func_t = decltype(&GetObjectInSlot);
			static REL::Relocation<func_t> func{ REL::ID(419334) };
			return func(actor, slotIndex);
		}

		RE::BGSBipedObjectForm* GetBipedObject(RE::TESBoundObject* object)
		{
			assert(REL::Module::IsAE());
			if (const auto armo = object->As<RE::TESObjectARMO>(); armo) {
				return armo;
			} else if (const auto arma = object->As<RE::TESObjectARMA>(); arma) {
				return arma;
			}
			return nullptr;
		}

		inline bool HasOverlappingSlot(RE::Actor* actor, RE::TESBoundObject* obj)
		{
			assert(REL::Module::IsAE());
			if (const auto biped = GetBipedObject(obj); biped) {
				for (int slot = 0; slot < RE::BIPED_OBJECT::kEditorTotal; ++slot) {
					if (const auto equipped = GetObjectInSlot(actor, slot); equipped && equipped->object) {
						if (const auto equippedBiped = GetBipedObject(equipped->object); equippedBiped) {
							if (biped->bipedModelData.bipedObjectSlots & equippedBiped->bipedModelData.bipedObjectSlots) {
								return true;
							}
						}
					}
				}
			}
			return false;
		}
	}

	void Manager::ProcessUpdateWornGear(RE::Actor* actor, RE::BGSOutfit* outfit, bool forceUpdate, std::function<void()> funcCall)
	{
		auto effectiveOutfit = outfit;
		bool isDefault = true;
		if (!IsSuspendedReplacement(actor)) {
			if (const auto worn = GetWornOutfit(actor); worn && worn->distributed) {
				effectiveOutfit = worn->distributed;
				isDefault = false;
			}
		}

		if (actor && !actor->HasOutfitItems(effectiveOutfit) && (!actor->IsDead() || !RE::BGSSaveLoadGame::GetSingleton()->GetChange(actor, 32))) {
			if (auto changes = actor->GetInventoryChanges(); changes) {
				auto level = actor->GetLevel();
				logger::debug("[🧥] Initializing worn outfit {} for {}", *effectiveOutfit, *actor);
				changes->InitOutfitItems(effectiveOutfit, level);
			}
		}

		// Logic related to horses only appears in AE version of the game.
		// SE only checks the outfit as written above.
		if (actor && actor->IsHorse() && REL::Module::IsAE()) {
			for (const auto& item : effectiveOutfit->outfitItems) {
				if (const auto obj = item->As<RE::TESBoundObject>(); obj) {
					if (utils::HasOverlappingSlot(actor, obj)) {
						logger::debug("[🧥] {} has equipped something in slot for {}", *actor, *obj);
						return;
					}
				}
			}
		}

		logger::debug("[🧥] Equipping {} outfit {} to {}", isDefault ? "default" : "distributed", *effectiveOutfit, *actor);
		AddWornOutfit(actor, effectiveOutfit, forceUpdate, false);
	}
}
