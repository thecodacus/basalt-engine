-- Audio.test.lua -- the `Audio` module and the `AudioSource` component methods of
-- 09-Scripting.md sections 9.6.11 and 9.6.7, over the scene's two sources (13-
-- Testing.md section 13.4.3).
--
-- The session runs headless, so the engine has no device: what can be asserted is
-- the state machine -- what is playing, what is paused, where playback stands --
-- plus the module's handles and raises. Loudness is the audio engine's own test
-- (Audio: play produces signal), not this file's.

return {
	Scene = "Scenes/AllFeatures.scene",
	TimeoutFrames = 600,
	Tags = { "Audio" },

	Tests = {
		AudioSource = function()
			-- The scene's `Sfx` source plays on start, which is what OnRuntimeStart
			-- handed the instance.
			local sfx = Scene.FindByName("Sfx").AudioSource
			Test.Assert(sfx ~= nil, "the scene's Sfx entity carries an AudioSource")
			Test.Assert(sfx:IsPlaying(), "PlayOnStart is playing")
			Test.Assert(not sfx:IsPaused(), "and is not paused")

			local length = sfx:GetLength()
			Test.Assert(length > 0.5, "GetLength reports the clip's length in seconds")

			sfx:Pause()
			Test.Assert(sfx:IsPaused(), "Pause pauses")
			Test.Assert(not sfx:IsPlaying(), "and a paused source is not playing")

			sfx:Resume()
			Test.Assert(not sfx:IsPaused(), "Resume resumes")
			Test.Assert(sfx:IsPlaying(), "and playback continues")

			sfx:Seek(0.5)
			local position = sfx:GetPlaybackPosition()
			Test.Assert(position >= 0.4, "Seek moves playback to the given second")

			-- Section 8.3.2: a position past the end clamps instead of erroring.
			sfx:Seek(9999)
			Test.Assert(sfx:GetPlaybackPosition() <= length + 0.001, "Seek clamps to the clip's length")

			sfx:Stop()
			Test.Assert(not sfx:IsPlaying(), "Stop stops")

			sfx:Play()
			Test.Assert(sfx:IsPlaying(), "and Play starts it again")
			Test.Assert(sfx:GetPlaybackPosition() < 0.4, "from the beginning")
			sfx:Stop()

			-- The music source is 2D and looping; its state answers the same way.
			local music = Scene.FindByName("Music").AudioSource
			Test.Assert(music:IsPlaying(), "the 2D music source plays too")
			music:Stop()
			Test.Pass()
		end,

		Audio = function()
			-- The clip as an `Asset`, the way the content browser hands it over.
			local clip = Assets.Get("Audio/Sine440_1s.ogg")
			Test.Assert(clip ~= nil, "Assets.Get loads the project's clip")

			local voice = Audio.PlayOneShot(clip, Vec3(0, 1, 0), 0.5, "SFX")
			Test.Assert(voice ~= nil, "PlayOneShot returns a voice")
			Test.Assert(type(voice.Slot) == "number" and voice.Slot >= 0, "the voice names its slot")
			Test.Assert(type(voice.Serial) == "number" and voice.Serial > 0, "and its serial")

			-- The same clip as a path, with no position: 2D.
			Test.Assert(Audio.PlayOneShot("Audio/Sine440_1s.ogg") ~= nil, "PlayOneShot accepts a path")

			-- A voice that already finished or was stolen is a no-op, not a raise.
			Audio.StopOneShot(voice)
			Audio.StopOneShot(voice)

			-- A path the registry does not know is nil, with the engine's warning.
			Test.Assert(Audio.PlayOneShot("NoSuchAudio.ogg") == nil, "an unknown clip plays nothing")

			-- The group volumes round-trip; out of range clamps inside the engine.
			Audio.SetGroupVolume("Music", 0.5)
			Test.Assert(Audio.GetGroupVolume("Music") == 0.5, "SetGroupVolume and GetGroupVolume round-trip")
			Audio.SetGroupVolume("Music", 5)
			Test.Assert(Audio.GetGroupVolume("Music") == 1, "a volume above one clamps")
			Audio.SetGroupVolume("Music", 1)

			-- Wrong arguments raise the messages the binding names.
			local okClip, clipErr = pcall(Audio.PlayOneShot, 42)
			Test.Assert(not okClip and clipErr:find("AudioClip") ~= nil, "PlayOneShot raises for a non-clip")

			local okGroup, groupErr = pcall(Audio.SetGroupVolume, "Nope", 1)
			Test.Assert(not okGroup and groupErr:find("Master") ~= nil, "SetGroupVolume raises for an unknown group")

			local okVoice, voiceErr = pcall(Audio.StopOneShot, 42)
			Test.Assert(not okVoice and voiceErr:find("Voice") ~= nil, "StopOneShot raises for a non-voice")

			-- StopAll silences the scene's sources with the one-shots.
			Scene.FindByName("Sfx").AudioSource:Play()
			Audio.StopAll()
			Test.Assert(not Scene.FindByName("Sfx").AudioSource:IsPlaying(), "StopAll stops every source")
			Test.Pass()
		end,
	},
}