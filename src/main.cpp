#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace geode::prelude;

namespace {
	constexpr std::uint32_t kFileMagic = 0x50424731;
	constexpr std::uint32_t kFileVersion = 1;
	constexpr std::uint32_t kMaxFrames = 500'000;

	struct GhostFrame {
		float x;
		float y;
		float rotation;
		std::uint8_t iconType;
		std::int32_t iconID;
		bool flipped;
	};

	struct GhostRun {
		std::vector<GhostFrame> frames;
		float seconds = 0.f;
		std::int32_t primaryColor = 0;
		std::int32_t secondaryColor = 0;
	};

	bool writeFrame(std::ostream& file, GhostFrame const& frame) {
		file.write(reinterpret_cast<char const*>(&frame.x), sizeof(frame.x));
		file.write(reinterpret_cast<char const*>(&frame.y), sizeof(frame.y));
		file.write(reinterpret_cast<char const*>(&frame.rotation), sizeof(frame.rotation));
		file.write(reinterpret_cast<char const*>(&frame.iconType), sizeof(frame.iconType));
		file.write(reinterpret_cast<char const*>(&frame.iconID), sizeof(frame.iconID));
		file.write(reinterpret_cast<char const*>(&frame.flipped), sizeof(frame.flipped));
		return file.good();
	}

	bool readFrame(std::istream& file, GhostFrame& frame) {
		file.read(reinterpret_cast<char*>(&frame.x), sizeof(frame.x));
		file.read(reinterpret_cast<char*>(&frame.y), sizeof(frame.y));
		file.read(reinterpret_cast<char*>(&frame.rotation), sizeof(frame.rotation));
		file.read(reinterpret_cast<char*>(&frame.iconType), sizeof(frame.iconType));
		file.read(reinterpret_cast<char*>(&frame.iconID), sizeof(frame.iconID));
		file.read(reinterpret_cast<char*>(&frame.flipped), sizeof(frame.flipped));

		return file.good()
			&& std::isfinite(frame.x)
			&& std::isfinite(frame.y)
			&& std::isfinite(frame.rotation)
			&& frame.iconType <= static_cast<std::uint8_t>(IconType::Jetpack);
	}

	std::uint64_t hashLevel(std::string const& data) {
		std::uint64_t hash = 14695981039346656037ull;
		for (unsigned char byte : data) {
			hash ^= byte;
			hash *= 1099511628211ull;
		}
		return hash;
	}

	IconType iconTypeForPlayer(PlayerObject* player, bool platformer) {
		if (player->m_isRobot) return IconType::Robot;
		if (player->m_isSpider) return IconType::Spider;
		if (player->m_isSwing) return IconType::Swing;
		if (player->m_isDart) return IconType::Wave;
		if (player->m_isBird) return IconType::Ufo;
		if (player->m_isBall) return IconType::Ball;
		if (player->m_isShip) {
			return platformer ? IconType::Jetpack : IconType::Ship;
		}
		return IconType::Cube;
	}

	int iconIDForType(GameManager* manager, IconType type) {
		switch (type) {
			case IconType::Ship: return manager->getPlayerShip();
			case IconType::Ball: return manager->getPlayerBall();
			case IconType::Ufo: return manager->getPlayerBird();
			case IconType::Wave: return manager->getPlayerDart();
			case IconType::Robot: return manager->getPlayerRobot();
			case IconType::Spider: return manager->getPlayerSpider();
			case IconType::Swing: return manager->getPlayerSwing();
			case IconType::Jetpack: return manager->getPlayerJetpack();
			default: return manager->getPlayerFrame();
		}
	}
}

class $modify(PlatformerGhostPlayLayer, PlayLayer) {
	struct Fields {
		GhostRun bestRun;
		GhostRun currentRun;
		SimplePlayer* ghost = nullptr;
		std::size_t replayFrame = 0;
		bool isPlatformer = false;
		bool hasGhostIcon = false;
		std::uint8_t ghostIconType = 0;
		std::int32_t ghostIconID = -1;
	};

	asp::fs::Path savePath() const {
		auto levelID = m_level ? m_level->m_levelID.value() : 0;
		auto levelHash = m_level ? hashLevel(m_level->m_levelString) : 0;
		return Mod::get()->getSaveDir()
			/ fmt::format("best-platformer-{}-{:016x}.bin", levelID, levelHash);
	}

	void loadBestRun() {
		std::ifstream file(savePath().c_str(), std::ios::binary);
		if (!file) return;

		std::uint32_t magic = 0;
		std::uint32_t version = 0;
		std::uint32_t frameCount = 0;
		GhostRun loaded;

		file.read(reinterpret_cast<char*>(&magic), sizeof(magic));
		file.read(reinterpret_cast<char*>(&version), sizeof(version));
		file.read(reinterpret_cast<char*>(&loaded.seconds), sizeof(loaded.seconds));
		file.read(reinterpret_cast<char*>(&loaded.primaryColor), sizeof(loaded.primaryColor));
		file.read(reinterpret_cast<char*>(&loaded.secondaryColor), sizeof(loaded.secondaryColor));
		file.read(reinterpret_cast<char*>(&frameCount), sizeof(frameCount));

		if (!file.good() || magic != kFileMagic || version != kFileVersion
			|| frameCount == 0 || frameCount > kMaxFrames
			|| !std::isfinite(loaded.seconds) || loaded.seconds <= 0.f) {
			log::warn("Ignoring invalid Platformer ghost file for level {}", m_level->m_levelName);
			return;
		}

		loaded.frames.resize(frameCount);
		for (auto& frame : loaded.frames) {
			if (!readFrame(file, frame)) {
				log::warn("Ignoring truncated Platformer ghost file for level {}", m_level->m_levelName);
				return;
			}
		}

		m_fields->bestRun = std::move(loaded);
	}

	bool saveBestRun() {
		if (m_fields->currentRun.frames.empty()
			|| m_fields->currentRun.frames.size() > kMaxFrames
			|| !std::isfinite(m_fields->currentRun.seconds)
			|| m_fields->currentRun.seconds <= 0.f) {
			return false;
		}

		auto path = savePath();
		std::ofstream file(path.c_str(), std::ios::binary | std::ios::trunc);
		if (!file) {
			log::error("Could not save Platformer ghost for level {}", m_level->m_levelName);
			return false;
		}

		auto frameCount = static_cast<std::uint32_t>(m_fields->currentRun.frames.size());
		file.write(reinterpret_cast<char const*>(&kFileMagic), sizeof(kFileMagic));
		file.write(reinterpret_cast<char const*>(&kFileVersion), sizeof(kFileVersion));
		file.write(reinterpret_cast<char const*>(&m_fields->currentRun.seconds), sizeof(float));
		file.write(reinterpret_cast<char const*>(&m_fields->currentRun.primaryColor), sizeof(std::int32_t));
		file.write(reinterpret_cast<char const*>(&m_fields->currentRun.secondaryColor), sizeof(std::int32_t));
		file.write(reinterpret_cast<char const*>(&frameCount), sizeof(frameCount));

		for (auto const& frame : m_fields->currentRun.frames) {
			if (!writeFrame(file, frame)) {
				log::error("Could not finish saving Platformer ghost for level {}", m_level->m_levelName);
				return false;
			}
		}

		if (!file.good()) {
			log::error("Could not finish saving Platformer ghost for level {}", m_level->m_levelName);
			return false;
		}

		m_fields->bestRun = m_fields->currentRun;
		return true;
	}

	GhostFrame captureFrame() {
		auto* manager = GameManager::sharedState();
		auto iconType = iconTypeForPlayer(m_player1, m_fields->isPlatformer);
		return {
			m_player1->getPositionX(),
			m_player1->getPositionY(),
			m_player1->getRotation(),
			static_cast<std::uint8_t>(iconType),
			iconIDForType(manager, iconType),
			m_player1->m_isUpsideDown,
		};
	}

	void createGhost() {
		if (m_fields->bestRun.frames.empty() || !m_objectLayer) return;

		auto* manager = GameManager::sharedState();
		m_fields->ghost = SimplePlayer::create(manager->getPlayerFrame());
		if (!m_fields->ghost) return;

		m_fields->ghost->setColors(
			manager->colorForIdx(m_fields->bestRun.primaryColor),
			manager->colorForIdx(m_fields->bestRun.secondaryColor)
		);
		m_fields->ghost->setOpacity(110);
		m_fields->ghost->setScale(0.95f);
		m_fields->ghost->setVisible(false);
		m_objectLayer->addChild(m_fields->ghost, 10);
	}

	void updateGhost() {
		auto const& frames = m_fields->bestRun.frames;
		if (!m_fields->ghost || m_fields->replayFrame >= frames.size()) {
			if (m_fields->ghost) m_fields->ghost->setVisible(false);
			return;
		}

		auto const& frame = frames[m_fields->replayFrame];
		if (!m_fields->hasGhostIcon
			|| m_fields->ghostIconType != frame.iconType
			|| m_fields->ghostIconID != frame.iconID) {
			m_fields->ghost->updatePlayerFrame(
				frame.iconID,
				static_cast<IconType>(frame.iconType)
			);
			m_fields->ghostIconType = frame.iconType;
			m_fields->ghostIconID = frame.iconID;
			m_fields->hasGhostIcon = true;
		}
		m_fields->ghost->setPosition({frame.x, frame.y});
		m_fields->ghost->setRotation(frame.rotation);
		m_fields->ghost->setFlipY(frame.flipped);
		m_fields->ghost->setVisible(true);
	}

	bool init(GJGameLevel* level, bool dontCreateObjects) {
		if (!PlayLayer::init(level, dontCreateObjects)) return false;

		m_fields->isPlatformer = level && level->isPlatformer();
		if (m_fields->isPlatformer) {
			loadBestRun();
			createGhost();
		}
		return true;
	}

	void postUpdate(float dt) {
		if (m_fields->isPlatformer && m_player1
			&& m_fields->currentRun.frames.size() < kMaxFrames) {
			if (m_fields->currentRun.frames.empty()) {
				auto* manager = GameManager::sharedState();
				m_fields->currentRun.primaryColor = manager->getPlayerColor();
				m_fields->currentRun.secondaryColor = manager->getPlayerColor2();
			}
			m_fields->currentRun.frames.push_back(captureFrame());
			if (std::isfinite(dt) && dt > 0.f) {
				m_fields->currentRun.seconds += dt;
			}
		}

		PlayLayer::postUpdate(dt);

		if (!m_fields->isPlatformer) return;
		updateGhost();
		++m_fields->replayFrame;
	}

	void resetLevel() {
		PlayLayer::resetLevel();
		if (!m_fields->isPlatformer) return;

		m_fields->currentRun = {};
		m_fields->replayFrame = 0;
		m_fields->hasGhostIcon = false;
		if (m_fields->ghost) m_fields->ghost->setVisible(false);
	}

	void levelComplete() {
		if (m_fields->isPlatformer && !m_isPracticeMode
			&& (m_fields->bestRun.frames.empty()
				|| m_fields->currentRun.seconds < m_fields->bestRun.seconds)) {
			saveBestRun();
		}
		PlayLayer::levelComplete();
	}
};
