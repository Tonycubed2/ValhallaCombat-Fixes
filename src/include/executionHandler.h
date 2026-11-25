#pragma once
#include "lib/robin_hood.h"
#include <chrono>
#include <mutex>
#include <string_view>
#include <unordered_map>
/*Class handling all executions*/
class executionHandler {
public:

	bool executionKeyDown;
	/*Mapping of all active executors -> people being executed.*/
	robin_hood::unordered_map<RE::Actor*, RE::Actor*> executionMap;
	static executionHandler* GetSingleton()
	{
		static executionHandler singleton;
		return  std::addressof(singleton);
	}

	/*Iterate through every actor that can be excuted, check their range to the player.
	* attempt to execute the actor closest to the player.
	* */
	void tryPcExecution();

	/*Play one execution idle (the vector overload picks one at random).
	The idle is started on the game's main thread on the next task tick, and only if both
	actors are still in a state where a paired animation can safely start.*/
	void queueExecutionIdle(RE::Actor* a_executor, RE::Actor* a_victim, RE::TESIdleForm* a_executionIdle, int i = 1);
	void queueExecutionIdle(RE::Actor* a_executor, RE::Actor* a_victim, std::vector<RE::TESIdleForm*> a_executionIdleV, int i = 1);

	/*Attempt an execution. Help aggressor decide which killmove to use
	based on aggressor/victim's relative position, rotation, and victim's race.
	Also performs a check on whether the aggressor can execute victim.
	@param executor: actor to perform killmove.
	@param victim: actor to be executed.*/
	bool attemptExecute(RE::Actor* executor, RE::Actor* victim);

	/*True while the actor is in any synchronized (paired) animation: a killmove from any mod,
	an execution, a grab, a paired furniture/idle animation.*/
	static bool isInPairedAnimation(RE::Actor* a_actor);

	/*True while the actor is ragdolled, getting up, or otherwise unable to start a paired idle.*/
	static bool canStartPairedIdle(RE::Actor* a_actor);

	/*Diagnostics: logs animation events of actors taking part in an execution, for 20 seconds after it starts.*/
	void logExecutionAnimEvent(const RE::TESObjectREFR* a_holder, std::string_view a_tag);

private:
	void executeHumanoid(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeDraugr(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeFalmer(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeSpider(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeGargoyle(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeGiant(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeBear(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeSabreCat(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeWolf(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeTroll(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeHagraven(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeSpriggan(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeBoar(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeRiekling(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeAshHopper(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeSteamCenturion(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeDwarvenBallista(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeChaurusFlyer(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeLurker(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);
	void executeDragon(RE::Actor* executer, RE::Actor* victim, RE::WEAPON_TYPE weaponType);

	void trackExecution(RE::Actor* a_executor, RE::Actor* a_victim);

	std::mutex mtx_tracked;
	std::unordered_map<RE::FormID, std::chrono::steady_clock::time_point> trackedActors;
};

namespace inlineUtils
{
	inline void sendConsoleCommand(std::string a_command)
	{
		const auto scriptFactory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::Script>();
		const auto script = scriptFactory ? scriptFactory->Create() : nullptr;
		if (script) {
			const auto selectedRef = RE::Console::GetSelectedRef();
			script->SetCommand(a_command);
			script->CompileAndRun(selectedRef.get());
			delete script;
		}
	}

	/*Get a random element from this vector.
	@param in the vector containing strings.
	@return a random element from the vector.*/
	inline std::string getRandomStr(std::vector<std::string> in) {
		return in[rand() % in.size()];
	}

	/*Get a random element from this vector.
	@param in the vector containing strings.
	@return a random element from the vector.*/
	inline RE::TESIdleForm* getRandomIdle(std::vector<RE::TESIdleForm*> in) {
		auto i = rand() % in.size();
		return in[i];
	}
}
