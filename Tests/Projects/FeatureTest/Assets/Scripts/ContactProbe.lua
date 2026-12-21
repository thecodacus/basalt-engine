-- Assets/Scripts/ContactProbe.lua
-- The contact probe of the every-feature project's physics scene: it exists so a
-- test can watch 09-Scripting.md section 9.3.4's collision and trigger callbacks
-- arrive, which is the only way to see them -- nothing else hands a script an
-- `OnCollisionEnter`.
--
-- Every event is recorded rather than asserted here, so the test decides what
-- matters and this file stays a fixture. The order the engine dispatches in is
-- the order 07-Physics.md section 7.4.4 gives, and the table is kept in that
-- order for the test to read.

local ContactProbe = {}

function ContactProbe:OnCreate()
	self.Entered = {}
	self.Exited = {}
	self.Triggered = {}
	self.LeftTrigger = {}
	self.LastImpulse = 0
	self.Steps = 0
end

function ContactProbe:OnFixedUpdate()
	self.Steps = self.Steps + 1
end

function ContactProbe:OnCollisionEnter(other, contact)
	table.insert(self.Entered, other.Name)
	self.LastImpulse = contact.Impulse
	self.LastPoint = contact.Point
	self.LastNormal = contact.Normal
end

function ContactProbe:OnCollisionExit(other)
	table.insert(self.Exited, other.Name)
end

function ContactProbe:OnTriggerEnter(other)
	table.insert(self.Triggered, other.Name)
end

function ContactProbe:OnTriggerExit(other)
	table.insert(self.LeftTrigger, other.Name)
end

return ContactProbe
