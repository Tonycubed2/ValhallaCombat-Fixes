#include "include/executionHandler.h"
#include "include/data.h"
#include "include/settings.h"
#include "include/stunHandler.h"
#include "include/Utils.h"
#define DATA data::GetSingleton()
using namespace inlineUtils;

namespace
{
	std::string describe(RE::Actor* a_actor)
	{
		if (!a_actor) {
			return "<none>";
		}
		auto base = a_actor->GetActorBase();
		return std::format("{} [{:08X}]", a_actor->GetName(), base ? base->GetFormID() : 0u);
	}

	std::string describeIdle(RE::TESIdleForm* a_idle)
	{
		if (!a_idle) {
			return "<none>";
		}
		const char* edid = a_idle->GetFormEditorID();
		return std::format("{} [{:08X}] {}", edid && *edid ? edid : "?", a_idle->GetFormID(), a_idle->animEventName.c_str());
	}

	// Kill move state of an actor as the game sees it: IsInKillMove(), the raw actor bool flags,
	// and bIsSynced (true while the behavior graph is inside a synchronized/paired animation).
	std::string killMoveState(RE::Actor* a_actor)
	{
		if (!a_actor) {
			return "<none>";
		}
		bool synced = false;
		a_actor->GetGraphVariableBool("bIsSynced", synced);
		return std::format("{:08X} inKillMove={} boolFlags={:08X} bIsSynced={} dead={}", a_actor->GetFormID(), a_actor->IsInKillMove(),
			static_cast<std::uint32_t>(a_actor->GetActorRuntimeData().boolFlags.underlying()), synced, a_actor->IsDead());
	}

	// Logs the bool that Actor.PlayIdleWithTarget returned.
	class PlayIdleResult : public RE::BSScript::IStackCallbackFunctor
	{
	public:
		PlayIdleResult(std::string a_what) : what(std::move(a_what)) {}
		void operator()(RE::BSScript::Variable a_result) override
		{
			logger::info("[execution] {} started={}", what, a_result.IsBool() ? a_result.GetBool() : false);
		}
		void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}

	private:
		std::string what;
	};

	// Starts the paired idle through the game's own Papyrus function Actor.PlayIdleWithTarget, the same way
	// script mods start paired animations (Better Vampires' combat bite plays the same Vampire Animations this way
	// without crashing). Returns false if the call could not be queued.
	bool playIdleWithTarget(RE::Actor* a_executor, RE::TESIdleForm* a_idle, RE::Actor* a_victim, const std::string& a_what)
	{
		auto vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
		if (!vm) {
			return false;
		}
		auto policy = vm->GetObjectHandlePolicy();
		if (!policy) {
			return false;
		}
		// packing the actor makes sure it has a bound script object, exactly as when a script receives an Actor
		RE::BSScript::Variable self;
		RE::BSScript::PackValue(std::addressof(self), a_executor);
		const auto handle = policy->GetHandleForObject(static_cast<RE::VMTypeID>(a_executor->GetFormType()), a_executor);
		if (handle == policy->EmptyHandle()) {
			return false;
		}
		auto args = RE::MakeFunctionArguments(std::move(a_idle), static_cast<RE::TESObjectREFR*>(a_victim));
		RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback(new PlayIdleResult(a_what));
		return vm->DispatchMethodCall(handle, "Actor", "PlayIdleWithTarget", args, callback);
	}
}

bool executionHandler::isInPairedAnimation(RE::Actor* a_actor)
{
	if (!a_actor) {
		return false;
	}
	// bIsSynced is the behavior graph variable the game sets for the whole length of a synchronized (paired) animation
	bool synced = false;
	if (a_actor->GetGraphVariableBool("bIsSynced", synced) && synced) {
		return true;
	}
	return a_actor->IsInKillMove();
}

bool executionHandler::canStartPairedIdle(RE::Actor* a_actor)
{
	if (!a_actor || a_actor->IsDisabled() || !a_actor->Is3DLoaded() || Utils::Actor::isDead(a_actor)) {
		return false;
	}
	if (a_actor->IsInRagdollState() || a_actor->IsOnMount()) {
		return false;
	}
	auto process = a_actor->GetActorRuntimeData().currentProcess;
	if (!process || !process->InHighProcess()) {
		return false;
	}
	return !isInPairedAnimation(a_actor);
}

void executionHandler::trackExecution(RE::Actor* a_executor, RE::Actor* a_victim)
{
	std::lock_guard lock(mtx_tracked);
	const auto now = std::chrono::steady_clock::now();
	trackedActors[a_executor->GetFormID()] = now;
	trackedActors[a_victim->GetFormID()] = now;
}

void executionHandler::logExecutionAnimEvent(const RE::TESObjectREFR* a_holder, std::string_view a_tag)
{
	if (!a_holder) {
		return;
	}
	std::lock_guard lock(mtx_tracked);
	if (trackedActors.empty()) {
		return;
	}
	auto it = trackedActors.find(a_holder->GetFormID());
	if (it == trackedActors.end()) {
		return;
	}
	if (std::chrono::steady_clock::now() - it->second > std::chrono::seconds(20)) {
		trackedActors.erase(it);
		return;
	}
	if (a_tag == "KillMoveStart" || a_tag == "KillMoveEnd" || a_tag == "NPCKillMoveStart" || a_tag == "PairedKillTarget" || a_tag == "PairEnd" || a_tag == "NPCpairEnd" || a_tag == "VFD_VampireFeedTrigger") {
		auto actor = const_cast<RE::TESObjectREFR*>(a_holder)->As<RE::Actor>();
		logger::info("[execution] anim event on {:08X}: {} | {}", a_holder->GetFormID(), a_tag, killMoveState(actor));
		return;
	}
	logger::info("[execution] anim event on {:08X}: {}", a_holder->GetFormID(), a_tag);
}

void executionHandler::tryPcExecution() {

	auto pc = RE::PlayerCharacter::GetSingleton();
	if (!pc) {
		return;
	}
	RE::Actor* optimalVictim = nullptr; //optimal target to execute
	float curr_min_dist = HUGE_VALF; //minimum range to the optimal victim so far

	for (auto& handle : stunHandler::GetSingleton()->getStunBrokenActors()) {
		if (!handle) {
			continue;
		}
		auto actor = handle.get().get();
		
		if (!actor || !actor->Is3DLoaded() || Utils::Actor::isDead(actor) || actor->IsInKillMove() ||
			!actor->GetActorRuntimeData().currentProcess || !actor->GetActorRuntimeData().currentProcess->InHighProcess()) {
			continue;  // skip this one, keep looking at the other stun-broken actors
		}
		float dist = pc->GetPosition().GetDistance(actor->GetPosition());
		if (dist < 250) {
			if (dist < curr_min_dist) {
				curr_min_dist = dist;
				optimalVictim = actor;
			}
		}
	}
	
	if (optimalVictim) {
		attemptExecute(pc, optimalVictim);
	}

}
bool executionHandler::attemptExecute(RE::Actor* a_executor, RE::Actor* a_victim) {
	if (!a_executor || !a_victim) {
		return false;
	}
	//check if victim can be executed
	if (!settings::bStunToggle
		|| !Utils::Actor::isHumanoid(a_executor) || Utils::Actor::isDead(a_executor) || Utils::Actor::isDead(a_victim)
		|| !a_executor->Is3DLoaded() || !a_victim->Is3DLoaded()
		|| a_executor->IsInKillMove() || a_victim->IsInKillMove()
		|| a_executor->IsOnMount() || a_victim->IsOnMount()
		|| a_victim->IsPlayerRef() || a_victim->IsPlayerTeammate()
		|| a_victim->IsEssential() || a_victim->IsInKillMove() || a_victim->AsMagicTarget()->HasEffectWithArchetype(RE::MagicTarget::Archetype::kParalysis)) {
		return false;
	}

	// never start a second paired animation on top of one that is still running (or on a ragdolled actor):
	// the game tears both synchronized scenes down at the same time when they end
	if (!canStartPairedIdle(a_executor) || !canStartPairedIdle(a_victim)) {
		if (a_executor->IsPlayerRef()) {
			logger::info("[execution] skipped: {} -> {} (executor or victim busy: paired animation, ragdoll or not loaded)", describe(a_executor), describe(a_victim));
		}
		return false;
	}

	auto victimRace = a_victim->GetRace();
	if (!victimRace) {
		return false;
	}
	
	auto it2 = data::raceMapping.find(victimRace);
	if (it2 == data::raceMapping.end()) {
		return false;
	}
	auto victimRaceType = it2->second;

	RE::WEAPON_TYPE weaponType;
	auto weapon = Utils::Actor::getWieldingWeapon(a_executor);
	if (!weapon) {
		weaponType = RE::WEAPON_TYPE::kHandToHandMelee;
	}
	else {
		weaponType = weapon->GetWeaponType();
	}

	if (weaponType == RE::WEAPON_TYPE::kBow || weaponType == RE::WEAPON_TYPE::kCrossbow) {
		return false;
	}

#define RACE data::raceCatagory
	switch (victimRaceType) {
	case RACE::Humanoid: executeHumanoid(a_executor, a_victim, weaponType); break;
	case RACE::Undead: executeDraugr(a_executor, a_victim, weaponType); break;
	case RACE::Falmer: executeFalmer(a_executor, a_victim, weaponType); break;
	case RACE::Spider: executeSpider(a_executor, a_victim, weaponType); break;
	case RACE::Gargoyle: executeGargoyle(a_executor, a_victim, weaponType); break;
	case RACE::Giant: executeGiant(a_executor, a_victim, weaponType); break;
	case RACE::Bear: executeBear(a_executor, a_victim, weaponType); break;
	case RACE::SabreCat: executeSabreCat(a_executor, a_victim, weaponType); break;
	case RACE::Wolf: executeWolf(a_executor, a_victim, weaponType); break;
	case RACE::Troll: executeTroll(a_executor, a_victim, weaponType); break;
	case RACE::Boar: executeBoar(a_executor, a_victim, weaponType); break;
	case RACE::Hagraven: executeHagraven(a_executor, a_victim, weaponType); break;
	case RACE::Spriggan: executeSpriggan(a_executor, a_victim, weaponType); break;
	case RACE::Riekling: executeRiekling(a_executor, a_victim, weaponType); break;
	case RACE::AshHopper: executeAshHopper(a_executor, a_victim, weaponType); break;
	case RACE::SteamCenturion: executeSteamCenturion(a_executor, a_victim, weaponType); break;
	case RACE::DwarvenBallista: executeDwarvenBallista(a_executor, a_victim, weaponType); break;
	case RACE::ChaurusFlyer: executeChaurusFlyer(a_executor, a_victim, weaponType); break;
	case RACE::Lurker: executeLurker(a_executor, a_victim, weaponType); break;
	case RACE::Dragon: executeDragon(a_executor, a_victim, weaponType); break;
	default: return false;
	}
	return true;
};

void executionHandler::queueExecutionIdle(RE::Actor* a_executor, RE::Actor* a_victim, RE::TESIdleForm* a_executionIdle, int)
{
	if (!a_executor || !a_victim || !a_executionIdle) {
		return;
	}
	auto task = SKSE::GetTaskInterface();
	if (!task) {
		return;
	}
	// hold handles, not raw pointers: the actors are looked up again on the main thread when the task runs
	RE::ActorHandle executorHandle = a_executor->GetHandle();
	RE::ActorHandle victimHandle = a_victim->GetHandle();
	task->AddTask([executorHandle, victimHandle, a_executionIdle]() {
		auto executorPtr = executorHandle.get();
		auto victimPtr = victimHandle.get();
		auto executor = executorPtr.get();
		auto victim = victimPtr.get();
		if (!executor || !victim) {
			return;
		}
		auto self = executionHandler::GetSingleton();
		if (!canStartPairedIdle(executor) || !canStartPairedIdle(victim)) {
			logger::info("[execution] cancelled before start: {} -> {} (state changed)", describe(executor), describe(victim));
			return;
		}
		auto process = executor->GetActorRuntimeData().currentProcess;
		if (!process) {
			return;
		}
		self->trackExecution(executor, victim);
		const std::string what = std::format("{} -> {} idle {}", describe(executor), describe(victim), describeIdle(a_executionIdle));
		const bool started = RE::Offset::playPairedIdle(process, executor, RE::DEFAULT_OBJECT::kActionIdle, a_executionIdle, true, false, victim);
		logger::info("[execution] {} started={} | executor {} | victim {}", what, started, killMoveState(executor), killMoveState(victim));
	});
}

void executionHandler::queueExecutionIdle(RE::Actor* a_executor, RE::Actor* a_victim, std::vector<RE::TESIdleForm*> a_executionIdleVector, int i)
{
	if (a_executionIdleVector.empty()) {
		logger::error("[execution] no execution idles loaded for this weapon/race, execution skipped");
		return;
	}
	auto idle = *inlineUtils::select_randomly(a_executionIdleVector.begin(), a_executionIdleVector.end());
	queueExecutionIdle(a_executor, a_victim, idle, i);
}


void executionHandler::executeHumanoid(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE a_weaponType) {
	//logger::info("executing humanoid!");
	if (Utils::Actor::isDualWielding(a_executor)) {
		//logger::info("dual wielding!");
		queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_DW);
	}
	else if (Utils::Actor::isBackFacing(a_victim, a_executor)) {
		//logger::info("backstab!");
		switch (a_weaponType) {
		case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_2hw_Back); break;
		case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_2hm_Back); break;
		case RE::WEAPON_TYPE::kHandToHandMelee: queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_H2H_Back); break;
		default: queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_1hm_Back); break;
		}
	}
	else {
		switch (a_weaponType) {
		case RE::WEAPON_TYPE::kOneHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_Sword); break;
		case RE::WEAPON_TYPE::kOneHandDagger: queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_Dagger); break;
		case RE::WEAPON_TYPE::kOneHandAxe:  queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_Axe); break;
		case RE::WEAPON_TYPE::kOneHandMace:  queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_Mace); break;
		case RE::WEAPON_TYPE::kTwoHandAxe:  queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_2hw); break;
		case RE::WEAPON_TYPE::kTwoHandSword:  queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_GreatSword); break;
		case RE::WEAPON_TYPE::kHandToHandMelee:  queueExecutionIdle(a_executor, a_victim, data::KM_Humanoid_H2H); break;
		}
	}
};
void executionHandler::executeDraugr(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Undead_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Undead_2hm); break;
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Undead_1hm); break;
	}
};
void executionHandler::executeFalmer(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Falmer_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Falmer_2hm); break;
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Falmer_1hm);
	}
};
void executionHandler::executeSpider(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Spider_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Spider_2hm); break;
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Spider_1hm);
	}
}
void executionHandler::executeGargoyle(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Gargoyle_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Gargoyle_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Gargoyle_1hm); break;
	}
}
void executionHandler::executeGiant(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Giant_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Giant_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Giant_1hm); break;
	}
}
void executionHandler::executeBear(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Bear_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Bear_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Bear_1hm); break;
	}
}
void executionHandler::executeSabreCat(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_SabreCat_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_SabreCat_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_SabreCat_1hm); break;
	}
}
void executionHandler::executeWolf(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Wolf_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Wolf_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Wolf_1hm); break;
	}
}
void executionHandler::executeTroll(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Troll_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Troll_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Troll_1hm); break;
	}
}
void executionHandler::executeHagraven(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Hagraven_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Hagraven_2hm);  break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Hagraven_1hm); break;
	}
}
void executionHandler::executeSpriggan(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Spriggan_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Spriggan_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Spriggan_1hm); break;
	}
}
void executionHandler::executeBoar(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Boar_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Boar_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Boar_1hm); break;
	}
}
void executionHandler::executeRiekling(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Riekling_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Riekling_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Riekling_1hm); break;
	}
}
void executionHandler::executeAshHopper(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_AshHopper_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_AshHopper_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_AshHopper_1hm); break;
	}
}
void executionHandler::executeSteamCenturion(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Centurion_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Centurion_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Centurion_1hm); break;
	}
}
void executionHandler::executeDwarvenBallista(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Ballista_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Ballista_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Ballista_1hm); break;
	}
}
void executionHandler::executeChaurusFlyer(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_ChaurusFlyer_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_ChaurusFlyer_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_ChaurusFlyer_1hm); break;
	}
}
void executionHandler::executeLurker(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Lurker_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Lurker_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Lurker_1hm); break;
	}
}
void executionHandler::executeDragon(RE::Actor* a_executor, RE::Actor* a_victim, RE::WEAPON_TYPE weaponType) {
	switch (weaponType) {
	case RE::WEAPON_TYPE::kHandToHandMelee: break;
	case RE::WEAPON_TYPE::kTwoHandAxe: queueExecutionIdle(a_executor, a_victim, data::KM_Dragon_2hw); break;
	case RE::WEAPON_TYPE::kTwoHandSword: queueExecutionIdle(a_executor, a_victim, data::KM_Dragon_2hm); break;
	default: queueExecutionIdle(a_executor, a_victim, data::KM_Dragon_1hm); break;
	}
}

