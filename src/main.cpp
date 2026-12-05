#include <itu_engine.hpp>
#include <gameObjectsLib.hpp>
#include <optional>
#include <algorithm>

#include <bits/stdc++.h>
using namespace std;

const float GRAVITY = -9.8f;

const int COLLISION_FILTER_PLAYER         = 0b00001;
const int COLLISION_FILTER_SCORE_OBSTACLE = 0b00010;
const int COLLISION_FILTER_OBSTACLE		  = 0b00100;
const int COLLISION_KILLER				  = 0b01000;

const int ENTITY_COUNT = 1000;
const float ball_radius          = 0.3f;

// launcher
// The launcher is a thin plate on a spring. While holding SPACE it pushes the plate down with a force
// that grows over time (power). Releasing SPACE removes the force and the spring fires the plate up.
const float power_min    = 0.0f;
const float power_max    = 4500.0f * 4;	// max downward force on the plate (N)
// compression = F / k, where k = mass * (2 * PI * hertz)^2 (~227 N/m for hertz = 6)
// mass = density * area
// (area is from b2MakeBox(0.4, 0.1) so 0.8 * 0.2 = 0.16
// shape_def.density = 1.0f in create_dynamic_box)
const float charge_speed = 4500.0f * 4;	// force gained per second while SPACE is held (full charge takes ~1 s)
const float launcher_spring_length = 3.0f;

bool DEBUG_render_textures = true;
bool DEBUG_render_outlines = false;
bool DEBUG_physics = true;

b2DebugDraw debug_draw;


enum LauncherPhase
{
	LAUNCHER_PHASE_READY,        // ball rests on the launcher
	LAUNCHER_PHASE_BALL_IN_PLAY  // ball has been launched
};

enum EntityType
{
	BOUNCY = 0,
	PLAYERTYPE = 1,
	DEFAULT = 2,
};

bool operator<(const b2BodyId& lhs, const b2BodyId& rhs)
{
    return lhs.index1 < rhs.index1;
}

bool operator==(const b2ShapeId& lhs, const b2ShapeId& rhs)
{
    return lhs.index1 == rhs.index1;
}

struct Entity
{
	Sprite      sprite;
	Transform2D transform;
	b2BodyId    body_id;
	vec2f       velocity;
	EntityType	type;

	Entity(optional<EntityType> type = DEFAULT){
		this->type = type.value();
	}

};


struct Score_Entity : Entity
{
	int 	score;

	Score_Entity(int score) : Entity()
	{
		this->score = score;
	}
};

struct Bouncy_Entity : Score_Entity
{
	float 	strength;

	Bouncy_Entity(int score, float strength) : Score_Entity(score)
	{
		this->strength = strength;
		this->type = BOUNCY;
	}
};


struct PinballGameState
{

	float 					power;
	b2BodyId*			 	ball_body_id;

	b2BodyId 				launcher_body_id;
	b2BodyId 				flipper_left_id;
	b2BodyId 				flipper_right_id;

	b2WorldId 				world_id;
	SDL_Texture* 			atlas;
	SDL_Texture* 			background;

	map<b2BodyId, Entity*> 	entities;
	list<b2ShapeId>			shape_ids;
	int 					entities_alive_count;
	int 					score;
	int 					lives;

};

static void entity_create(PinballGameState* state, Entity * entity, b2BodyId bodyId)
{
	if(!(state->entities_alive_count < ENTITY_COUNT))
		// NOTE: this might as well be an assert, if we don't have a way to recover/handle it
		return;

	// // concise version
	//return &state->entities[state->entities_alive_count++];

	state->entities[bodyId] = entity;
	++state->entities_alive_count;
	return;
}

// NOTE: this only works if nobody holds references to other entities!
//       if that were the case, we couldn't swap them around.
//       We will see in later lectures how to handle this kind of problems
static void entity_destroy(PinballGameState* state, b2BodyId bodyId)
{
	// NOTE: here we want to fail hard, nobody should pass us a pointer not gotten from `entity_create()`
	list<b2ShapeId>::iterator it = state->shape_ids.begin();
	
	while (it != state->shape_ids.end()){
		b2ShapeId shape = *it;
		
		int32_t index =	b2Shape_GetBody(shape).index1;
		if(index == bodyId.index1){
			SDL_Log("removing shape: %d", shape.index1);
			it = state->shape_ids.erase(it);
			b2DestroyShape(shape, false);
			continue;
		}
		it++;
	}
	SDL_Log("removing body: %d", bodyId.index1);
	state->entities.erase(bodyId);
	b2DestroyBody(bodyId);
	--state->entities_alive_count;
}




static void game_init(EngineContext* context, PinballGameState* state)
{
	itu_lib_input_set_mapping_keyboard(context, SDLK_A, BTN_TYPE_LEFT);
	itu_lib_input_set_mapping_keyboard(context, SDLK_LEFT, BTN_TYPE_LEFT);
	itu_lib_input_set_mapping_keyboard(context, SDLK_D, BTN_TYPE_RIGHT);
	itu_lib_input_set_mapping_keyboard(context, SDLK_RIGHT, BTN_TYPE_RIGHT);
	itu_lib_input_set_mapping_keyboard(context, SDLK_S, BTN_TYPE_ACTION_0);
	itu_lib_input_set_mapping_keyboard(context, SDLK_DOWN, BTN_TYPE_ACTION_0);
	itu_lib_input_set_mapping_keyboard(context, SDLK_SPACE, BTN_TYPE_ACTION_0);

	itu_lib_input_set_mapping_keyboard(context, SDLK_F1, BTN_TYPE_DEBUG_F1);
	itu_lib_input_set_mapping_keyboard(context, SDLK_TAB, BTN_TYPE_DEBUG_RESET);
	
	state->entities = {};

	state->atlas = itu_resources_texture_create(context, "data/kenney/tiny_dungeon_packed.png", SDL_SCALEMODE_NEAREST);
	state->background = itu_resources_texture_create(context, "data/background.png", SDL_SCALEMODE_NEAREST);

	state->world_id = { 0 };
}

static b2BodyId create_static_box(PinballGameState* state, vec2f position, vec2f size, optional<float> rotation = 0)
{
	b2BodyDef  body_def  = b2DefaultBodyDef();
    b2ShapeDef shape_def = b2DefaultShapeDef();
    b2Polygon  polygon   = b2MakeBox(size.x, size.y);
	Entity*    entity    = new Entity();

	body_def.position = b2Vec2{position.x, position.y};
    body_def.rotation = b2MakeRot(-DEG_2_RAD * *rotation);

	shape_def.enableHitEvents     = true;
	shape_def.enableContactEvents = true;
	shape_def.filter.categoryBits = COLLISION_FILTER_OBSTACLE;
	shape_def.filter.maskBits     = COLLISION_FILTER_PLAYER;

	

    entity->body_id = b2CreateBody(state->world_id, &body_def);
    b2ShapeId shapeId = b2CreatePolygonShape(entity->body_id, &shape_def, &polygon);


	entity_create(state, entity, entity->body_id);
	
	return entity->body_id;
}

static b2BodyId create_kill_zone(PinballGameState* state, vec2f position, vec2f size, optional<float> rotation = 0)
{
	b2BodyDef  body_def  = b2DefaultBodyDef();
    b2ShapeDef shape_def = b2DefaultShapeDef();
    b2Polygon  polygon   = b2MakeBox(size.x, size.y);
	Entity*    entity    = new Entity();

	body_def.position = b2Vec2{position.x, position.y};
    body_def.rotation = b2MakeRot(-DEG_2_RAD * *rotation);
	shape_def.isSensor 			  = true;
	shape_def.enableSensorEvents  = true;

	shape_def.filter.categoryBits = COLLISION_KILLER;
	shape_def.filter.maskBits     = COLLISION_FILTER_PLAYER;

    entity->body_id = b2CreateBody(state->world_id, &body_def);
    b2CreatePolygonShape(entity->body_id, &shape_def, &polygon);
	entity_create(state, entity, entity->body_id);
	
	return entity->body_id;
}

static b2BodyId create_new_ball(PinballGameState* state, EngineContext * context, vec2f position, float scale, optional<float> rotation = 0)
{
	b2BodyDef  body_def  = b2DefaultBodyDef();
    b2ShapeDef shape_def = b2DefaultShapeDef();
    b2Circle circle		 = { { 0, 0 }, scale };

	Entity*    entity    = new Entity(PLAYERTYPE);
	entity->transform.scale = vec2f{1, 1} * scale;
	entity->transform.rotation = *rotation;
	
	itu_lib_sprite_init(
		&entity->sprite,
		state->atlas,
		itu_lib_sprite_get_source_rect(6, 7, 16, 16)
	);

	vec2f size = itu_lib_sprite_get_world_size(context, &entity->sprite, &entity->transform);
	vec2f offset = -mul_element_wise(size, entity->sprite.pivot - vec2f{ 0.5f, 0.5f });
	circle.center = b2Vec2{offset.x, offset.y};


	body_def.type      = b2_dynamicBody;
	body_def.position = b2Vec2{position.x, position.y};
	body_def.isEnabled = true;
    body_def.rotation = b2MakeRot(-DEG_2_RAD * *rotation);
	body_def.isBullet = true;
	// todo update box2d and game works !!!
	//bodyDef.safetyFactor = 0.01f;
	body_def.enableSleep = false;

	shape_def.density = 1;
	shape_def.enableHitEvents = true;
	shape_def.enableContactEvents = true;
	shape_def.enableSensorEvents = true;
	shape_def.filter.categoryBits = COLLISION_FILTER_PLAYER;
	shape_def.filter.maskBits     = COLLISION_FILTER_OBSTACLE | COLLISION_FILTER_SCORE_OBSTACLE | COLLISION_KILLER;

    entity->body_id = b2CreateBody(state->world_id, &body_def);
	b2ShapeId shapeId = b2CreateCircleShape(entity->body_id, &shape_def, &circle);

	b2Shape_SetRestitution(shapeId, 0.15f);


	entity_create(state, entity, entity->body_id);

	state->ball_body_id = &entity->body_id;

	
	return entity->body_id;

}

static b2BodyId create_score_obstacle(PinballGameState * state, EngineContext * context, b2Vec2 position, float scale, int score, 
	optional<bool> is_sensor = false){

	b2BodyDef  body_def  = b2DefaultBodyDef();
	body_def.type = b2_staticBody;


    b2ShapeDef shape_def = b2DefaultShapeDef();
    b2Circle circle;
	
	Score_Entity * entity = new Score_Entity(score);

	entity->transform.scale = vec2f{scale, scale};
	entity->transform.rotation = 0;
	entity->transform.position = vec2f{position.x, position.y};

	itu_lib_sprite_init(
		&entity->sprite,
		state->atlas,
		itu_lib_sprite_get_source_rect(7, 7, 16, 16)
	);

	vec2f size = itu_lib_sprite_get_world_size(context, &entity->sprite, &entity->transform);
	vec2f offset = -mul_element_wise(size, entity->sprite.pivot - vec2f{ 0.5f, 0.5f });

	circle.radius = scale * 0.5f;
	circle.center = b2Vec2{offset.x, offset.y};
	body_def.position = position;

	shape_def.density = 1;
	if(is_sensor == true)
	{
		shape_def.isSensor = true;
		shape_def.enableSensorEvents = true;
	}

	shape_def.filter.categoryBits = COLLISION_FILTER_SCORE_OBSTACLE;

	
	entity->body_id = b2CreateBody(state->world_id, &body_def);
	b2CreateCircleShape(entity->body_id, &shape_def, &circle);
	entity_create(state, entity, entity->body_id);


	return entity->body_id;

}

static b2BodyId create_bouncy_obstacle(PinballGameState * state, EngineContext * context, b2Vec2 position, float scale, int score, float bounce_strength){

	b2BodyDef  body_def  = b2DefaultBodyDef();
	body_def.type = b2_staticBody;

    b2ShapeDef shape_def = b2DefaultShapeDef();
    b2Circle circle;
	
	Bouncy_Entity * entity = new Bouncy_Entity(score, bounce_strength);

	entity->transform.scale = vec2f{scale, scale};
	entity->transform.rotation = 0;
	entity->transform.position = vec2f{position.x, position.y};

	itu_lib_sprite_init(
		&entity->sprite,
		state->atlas,
		itu_lib_sprite_get_source_rect(7, 7, 16, 16)
	);

	vec2f size = itu_lib_sprite_get_world_size(context, &entity->sprite, &entity->transform);
	vec2f offset = -mul_element_wise(size, entity->sprite.pivot - vec2f{ 0.5f, 0.5f });

	circle.radius = scale * 0.5f;
	circle.center = b2Vec2{offset.x, offset.y};
	body_def.position = position;

	shape_def.density = 1;

	shape_def.filter.categoryBits = COLLISION_FILTER_SCORE_OBSTACLE;

	entity->body_id = b2CreateBody(state->world_id, &body_def);
	b2CreateCircleShape(entity->body_id, &shape_def, &circle);
	entity_create(state, entity, entity->body_id);

	return entity->body_id;
}

static b2BodyId create_dynamic_box(PinballGameState* state, vec2f position, vec2f size, optional<float> rotation = 0)
{
	b2BodyDef  body_def  = b2DefaultBodyDef();
    b2ShapeDef shape_def = b2DefaultShapeDef();
    b2Polygon  polygon   = b2MakeBox(size.x, size.y);
	Entity*    entity    = new Entity();

	body_def.type     = b2_dynamicBody;
	body_def.position = b2Vec2{position.x, position.y};
    body_def.rotation = b2MakeRot(-DEG_2_RAD * *rotation);
	body_def.enableSleep = false;

	shape_def.density 			  = 1.0f;
    shape_def.material.friction   = 0.0f;
	shape_def.enableHitEvents     = true;
	shape_def.enableContactEvents = true;
	shape_def.filter.categoryBits = COLLISION_FILTER_OBSTACLE;

    entity->body_id = b2CreateBody(state->world_id, &body_def);
    b2CreatePolygonShape(entity->body_id, &shape_def, &polygon);
	entity_create(state, entity, entity->body_id);
	
	return entity->body_id;
}

static b2JointId create_joint_revolving(PinballGameState* state, b2BodyId a_body_id, vec2f a_point, optional<b2BodyId> b_body_id, vec2f b_point, optional<vec2f> limits = nullopt)
{
	b2RevoluteJointDef joint_def = b2DefaultRevoluteJointDef();

	if (!b_body_id)
	{
		b2BodyDef b_body_def = b2DefaultBodyDef();
		b_body_def.position = {b_point.x, b_point.y};
		b_body_def.rotation = b2Body_GetRotation(a_body_id);
		b_body_id = b2CreateBody(state->world_id, &b_body_def);
		b_point = VEC2F_ZERO;
	}

	if (limits)
	{
		joint_def.enableLimit = true;
		joint_def.lowerAngle = (-DEG_2_RAD * limits->x);
		joint_def.upperAngle = (-DEG_2_RAD * limits->y);
	}

    joint_def.bodyIdA = a_body_id;
    joint_def.bodyIdB = *b_body_id;
    joint_def.localAnchorA = {a_point.x, a_point.y};
    joint_def.localAnchorB = {b_point.x, b_point.y};

    return b2CreateRevoluteJoint(state->world_id, &joint_def);
}

static b2JointId create_joint_springing(PinballGameState* state, b2BodyId a_body_id, vec2f a_point, optional<b2BodyId> b_body_id, vec2f b_point)
{
	b2DistanceJointDef joint_def = b2DefaultDistanceJointDef();

	if (!b_body_id)
	{
		b2BodyDef b_body_def = b2DefaultBodyDef();
		b_body_def.position = {b_point.x, b_point.y};
		b_body_def.rotation = b2Body_GetRotation(a_body_id);
		b_body_id = b2CreateBody(state->world_id, &b_body_def);
		b_point = VEC2F_ZERO;
	}

	joint_def.enableSpring = true;
	joint_def.collideConnected = true;
	joint_def.hertz = 6.0f; // higher hertz = stiffer spring (compresses less but also launches slower for the same force)
	joint_def.dampingRatio = 0.1f;

	// length + limits
	joint_def.length = launcher_spring_length;
	joint_def.enableLimit = true;
	joint_def.minLength = 0.6f; // the plate can never be squashed below minLength
	joint_def.maxLength = launcher_spring_length + 0.5f;

    joint_def.bodyIdA = a_body_id;
    joint_def.bodyIdB = *b_body_id;
    joint_def.localAnchorA = {a_point.x, a_point.y};
    joint_def.localAnchorB = {b_point.x, b_point.y};

    return b2CreateDistanceJoint(state->world_id, &joint_def);
}

static b2JointId create_joint_axislock(PinballGameState* state, b2BodyId a_body_id, char axis)
{
	b2PrismaticJointDef joint_def = b2DefaultPrismaticJointDef();

	b2BodyDef b_body_def = b2DefaultBodyDef();
	b_body_def.position = b2Body_GetPosition(a_body_id);
	auto b_body_id = b2CreateBody(state->world_id, &b_body_def);

	switch (axis)
	{
		case 'x':
			joint_def.localAxisA = { 1.0f, 0.0f };
			break;
		case 'y':
			joint_def.localAxisA = { 0.0f, 1.0f };
			break;
	}

    joint_def.bodyIdA = a_body_id;
    joint_def.bodyIdB = b_body_id;

    return b2CreatePrismaticJoint(state->world_id, &joint_def);
}

static void add_score(PinballGameState* state, int added_score)
{
	state->score += added_score;
	SDL_Log("SCORE %i", state->score);
}

static void lose_life(PinballGameState* state, EngineContext * context, b2BodyId ballId)
{
	entity_destroy(state, ballId);
	state->lives--;

	if(state->lives <= 0){
		SDL_Log("YOU LOSE");
		return;
	}
	create_new_ball(state, context, {6.5f, -6.0f}, ball_radius);
}


static void game_reset(EngineContext* context, PinballGameState* state)
{
	if(b2World_IsValid(state->world_id))
		b2DestroyWorld(state->world_id);

	b2WorldDef def_world = b2DefaultWorldDef();
	def_world.gravity.y = GRAVITY;
	state->world_id = b2CreateWorld(&def_world);
	b2World_SetHitEventThreshold(state->world_id, -5);

	state->power = power_min;
	state->score = 0;
	state->lives = 3;

	// ball: dynamic body, disabled while it rests on the launcher

	create_new_ball(state, context, {6.5f, -6.0f}, ball_radius);

	/*
	
	//SphereObject

	create_score_obstacle(state, context, {0,0}, 1.5, 5, false);
	create_score_obstacle(state, context, {0, 3}, 1, 5, true);
	create_score_obstacle(state, context, {0, 5}, 0.5f, 5, true);


	create_bouncy_obstacle(state, context, {-3,1}, 1, 5, 5);
	create_bouncy_obstacle(state, context, {3,1}, 1, 5, 5);


	// walls

	
	create_static_box(state, {0.5f, 8.0f}, {5.5f, 0.1f});
	create_static_box(state, {0.5f, -8.0f}, {5.5f, 0.1f});
	create_static_box(state, {-5.0f, 0.0f}, {0.1f, 8.0f});
	create_static_box(state, {5.0f, -1.0f}, {0.1f, 7.0f});
	create_static_box(state, {6.0f, 0.0f}, {0.1f, 8.0f});
	create_static_box(state, {5.5f, 7.5f}, {0.8f, 0.1f}, 45);
	create_static_box(state, {-4.0f, -3.0f}, {1.3f, 0.1f}, 40);
	create_static_box(state, {4.0f, -3.0f}, {1.3f, 0.1f}, -40);
	*/

	float w = 0.1;

	// outer walls

	create_static_box(state, {0.5,-13}, {6.5,w});
	create_static_box(state, {0.5, 14}, {6.5,w});
	create_static_box(state, {-6, 0.5}, {w,13.5});
	create_static_box(state, { 7, 0.5}, {w,13.5});

	// inside bottom

	create_static_box(state, {6,-6}, {w, 7});

	create_static_box(state, {-3.8,-9.1}, {2.6, w}, 34);
	create_static_box(state, {3.8,-9.1}, {2.6, w}, -34);

	create_static_box(state, {-4.9,-5.3}, {w, 1.5});
	create_static_box(state, {4.9,-5.3}, {w, 1.5});
	create_static_box(state, {-3.76,-7.6}, {1.43,w}, 34);
	create_static_box(state, {3.76,-7.6}, {1.43,w}, -34);
	create_static_box(state, {-3.7,-7.3}, {1.5,w}, 34);
	create_static_box(state, {3.7,-7.3}, {1.5,w}, -34);
	
	create_static_box(state, {-3.8,-4.9}, {w, 0.9});
	create_static_box(state, {3.8,-4.9}, {w, 0.9});
	create_static_box(state, {-3.3,-6.1}, {0.7,w}, 34);
	create_static_box(state, {3.3,-6.1}, {0.7,w}, -34);

	// inside top

	/*
	create_static_box(state, {-5.2,-1.5}, {w, 0.8});
	create_static_box(state, {-4.8,-0.5}, {w, 0.3}, 80);
	
	create_static_box(state, {-4.3,0.5}, {w, 1}, 18);
	*/

	create_static_box(state, {7, 4.0}, {w, 1}, -20);
	
	// Dead zone

	create_kill_zone(state, {0.0f, -12.5f}, {6.0f, 0.5f});

    // flippers

	state->flipper_left_id = create_dynamic_box(state, {-1.5f, -8.7f}, {1.0f, 0.1f},     34);
	state->flipper_right_id = create_dynamic_box(state, {1.5f, -8.7f}, {1.0f, 0.1f}, 180-34);
	
    create_joint_revolving(state, state->flipper_left_id, {-1.1, 0}, nullopt, {-2.5, -8.1}, vec2f{80, 0});
	create_joint_revolving(state, state->flipper_right_id, {-1.1, 0}, nullopt, {2.5, -8.1}, vec2f{0, -80});

	// launcher: only the top moves
														// plate rests at y = -5.0
	state->launcher_body_id = create_dynamic_box(state, {6.5f, -10.0f}, {0.4f, 1.0f}, 0);
																					// y = -8
	create_joint_springing(state, state->launcher_body_id, {0.0f, 0.0f}, nullopt, {6.5f, -10.0f - launcher_spring_length});
	create_joint_axislock(state, state->launcher_body_id, 'y');

	// debug draw

	debug_draw.context = context;
	debug_draw.drawShapes = true;
	debug_draw.DrawSolidPolygonFcn = fn_box2d_wrapper_draw_polygon;
	debug_draw.DrawSolidCircleFcn  = fn_box2d_wrapper_draw_circle;

	// background img

	b2BodyDef  body_def  = b2DefaultBodyDef();
	Entity*    entity    = new Entity();

	itu_lib_sprite_init(
		&entity->sprite,
		state->background,
		itu_lib_sprite_get_source_rect(0, 0, 580, 1024)
	);
	
	entity->transform.scale = vec2f{0.458, 0.458};

	body_def.type     = b2_staticBody;
	body_def.position = b2Vec2{0.5, 0.25};

    entity->body_id = b2CreateBody(state->world_id, &body_def);

	entity_create(state, entity, entity->body_id);
}



static void game_update(EngineContext* context, PinballGameState* state)
{
	if(context->btn_isjustpressed[BTN_TYPE_DEBUG_RESET])
		game_reset(context, state);

	if(context->btn_isdown[BTN_TYPE_LEFT])
		b2Body_ApplyAngularImpulse(state->flipper_left_id, 5.0f, true);

	if(context->btn_isdown[BTN_TYPE_RIGHT])
		b2Body_ApplyAngularImpulse(state->flipper_right_id, -5.0f, true);

	if(context->btn_isdown[BTN_TYPE_ACTION_0])
	{
		state->power = min(state->power + charge_speed * context->delta, power_max);
		b2Body_ApplyForceToCenter(state->launcher_body_id, b2Vec2{0.0f, -state->power}, true);
	}
	else
		state->power = 0;
	

	{
		// BEGIN CONTACTS

		for(int i = 0; i < b2World_GetContactEvents(state->world_id).beginCount; ++i){
			b2ContactBeginTouchEvent event = b2World_GetContactEvents(state->world_id).beginEvents[i];
			b2Filter filter_a = b2Shape_GetFilter(event.shapeIdA);
			b2Filter filter_b = b2Shape_GetFilter(event.shapeIdB);
			if(filter_a.categoryBits & COLLISION_FILTER_SCORE_OBSTACLE){
				Score_Entity * entity = static_cast<Score_Entity *>(state->entities[b2Shape_GetBody(event.shapeIdA)]);
				add_score(state, entity->score);
				continue;
			}
		}

		// BEGIN HITS

		for(int i = 0; i < b2World_GetContactEvents(state->world_id).hitCount; ++i){
			b2ContactHitEvent event = b2World_GetContactEvents(state->world_id).hitEvents[i];
			
			b2Filter filter;
			b2ShapeId shapedId;
			b2ShapeId other;
			float mod = 1.0f;
			if(state->entities[b2Shape_GetBody(event.shapeIdA)]->type == PLAYERTYPE){
				filter = b2Shape_GetFilter(event.shapeIdB);
				shapedId = event.shapeIdB;
				other = event.shapeIdA;
				mod = -1.0f;
			}
			else{
				filter = b2Shape_GetFilter(event.shapeIdA);
				shapedId = event.shapeIdA;
				other = event.shapeIdA;
			}
			
			if(filter.categoryBits & COLLISION_FILTER_SCORE_OBSTACLE){
				if(state->entities[b2Shape_GetBody(shapedId)]->type == BOUNCY)
				{
					Bouncy_Entity * bouncer = static_cast<Bouncy_Entity *>(state->entities[b2Shape_GetBody(shapedId)]);
					float strength = bouncer->strength;
					add_score(state, bouncer->score);
					b2Body_ApplyLinearImpulse(b2Shape_GetBody(other), mod * event.normal * strength, event.point, true);
				}
				continue;
			}
		}

		// BEGIN SENSORS

		for(int i = 0; i < b2World_GetSensorEvents(state->world_id).beginCount; ++i){
			b2SensorBeginTouchEvent event = b2World_GetSensorEvents(state->world_id).beginEvents[i];
			b2Filter filter_a = b2Shape_GetFilter(event.sensorShapeId);
			
			if(filter_a.categoryBits & COLLISION_KILLER){		
				lose_life(state, context, b2Shape_GetBody(event.visitorShapeId));
				continue;
			}
			else if(filter_a.categoryBits & COLLISION_FILTER_SCORE_OBSTACLE)
			{
				Score_Entity * entity = static_cast<Score_Entity *>(state->entities[b2Shape_GetBody(event.sensorShapeId)]);
				add_score(state, entity->score);
				continue;
			}
		}

		// END CONTACTS

		for(int i = 0; i < b2World_GetContactEvents(state->world_id).endCount; ++i){
				b2ContactEndTouchEvent event = b2World_GetContactEvents(state->world_id).endEvents[i];

				b2Filter filter_a = b2Shape_GetFilter(event.shapeIdA);
				if(filter_a.categoryBits & COLLISION_FILTER_SCORE_OBSTACLE){					
					continue;
				}
		}
	}

	
}

static void game_render(EngineContext* context, PinballGameState* state)
{
    itu_lib_render_draw_world_grid(context);

    if(context->btn_isjustpressed[BTN_TYPE_DEBUG_F1]) DEBUG_render_textures = !DEBUG_render_textures;
    if(context->btn_isjustpressed[BTN_TYPE_DEBUG_F2]) DEBUG_render_outlines = !DEBUG_render_outlines;
    if(context->btn_isjustpressed[BTN_TYPE_DEBUG_F3]) DEBUG_physics = !DEBUG_physics;

    // entities
    for(auto pair : state->entities)
    {
        Entity * entity = pair.second;
        // render texture
        SDL_FRect rect_src = entity->sprite.rect;	
        SDL_FRect rect_dst;

        if(DEBUG_render_textures)
            itu_lib_sprite_render(context, &entity->sprite, &entity->transform);

        if(DEBUG_render_outlines)
            itu_lib_sprite_render_debug(context, &entity->sprite, &entity->transform);
    }

	// launcher body (fixed bottom, top follows the plate)
	{
		float top_y = b2Body_GetPosition(state->launcher_body_id).y + 1.0f;

		SDL_FRect world_rect;
		world_rect.x = 6.5f - 0.4f;
		world_rect.y = -12.9f;
		world_rect.w = 0.8f;
		world_rect.h = top_y - world_rect.y;

		SDL_FRect r = itu_lib_context_rect_global_to_screen(context, world_rect);
		itu_lib_render_screen_rect_fill(context->renderer, vec2f { r.x, r.y }, vec2f { r.w, r.h }, color { 1.0f, 0.753f, 0.796f, 1.0f }); // rgb(255, 192, 203)
	}

	{
		TTF_Font* Sans = TTF_OpenFont("Sans.ttf", 24);

		SDL_Color White = {255, 255, 255};

		string scoreString = "SCORE " + state->score;
		int value = scoreString.length();

		const char *cstr = scoreString.c_str();


		SDL_Surface* surfaceMessage =
			TTF_RenderText_Solid(Sans, cstr, 48, White); 

		SDL_Texture* Message = SDL_CreateTextureFromSurface(context->renderer, surfaceMessage);

		SDL_FRect Message_rect; 
		Message_rect.x = 0;  
		Message_rect.y = 0; 
		Message_rect.w = 100; 
		Message_rect.h = 100;

		SDL_RenderTexture(context->renderer, Message, NULL, &Message_rect);

		SDL_DestroySurface(surfaceMessage);
		SDL_DestroyTexture(Message);
	}

	

    if(DEBUG_physics)
        b2World_Draw(state->world_id, &debug_draw);

    // debug window
    itu_lib_render_draw_world_point(context, VEC2F_ZERO, 10, color { 1, 0, 1, 1 });

    SDL_SetRenderDrawColor(context->renderer, 0xFF, 0x00, 0xFF, 0xff);
    SDL_RenderRect(context->renderer, NULL);


}


int main(void)
{
	bool quit = false;
	EngineConfig config = EngineConfig();
	EngineContext context = { 0 };
	PinballGameState state = { };

	config.application_name = "Pinball Machine";
	config.step_per_second_fixed = 240;
	config.window_h = 960;

	itu_lib_context_init(&config, &context);
	itu_lib_imgui_setup(&context, true);
	itu_lib_context_set_active_camera(&context, &context.camera_default);

	game_init(&context, &state);
	game_reset(&context, &state);

	itu_lib_context_frame_timing_setup(&context);

	while(!quit)
	{
		quit = itu_lib_input_process_events(&context);

		if(context.btn_isjustpressed[BTN_TYPE_DEBUG_F1])
			context.debug_ui_show = !context.debug_ui_show;

		SDL_SetRenderDrawColor(context.renderer, 0x00, 0x00, 0x00, 0x00);
		SDL_RenderClear(context.renderer);

		itu_lib_imgui_frame_begin(&context);

		game_update(&context, &state);

		// physics (fixed step)
		{
			context.physics_steps_per_frame_count = 0;
			while(context.accumulator_physics >= context.target_framerate_fixed_ns && context.physics_steps_per_frame_count < config.physics_steps_per_frame_max)
			{
				b2World_Step(state.world_id, NS_TO_SECONDS(context.target_framerate_fixed_ns), 4);
				++context.physics_steps_per_frame_count;
				context.accumulator_physics -= context.target_framerate_fixed_ns;
			}
		}

		// entities
		for(auto pair : state.entities)
		{
			Entity * entity = pair.second;
			b2Vec2 physics_vel = b2Body_GetLinearVelocity(entity->body_id);
			b2Vec2 physics_pos = b2Body_GetPosition(entity->body_id);
			b2Rot  physics_rot = b2Body_GetRotation(entity->body_id);
			entity->velocity = value_cast(vec2f, physics_vel);
			entity->transform.position = value_cast(vec2f, physics_pos);
			entity->transform.rotation = b2Rot_GetAngle(physics_rot);
		}

		game_render(&context, &state);
		itu_lib_imgui_frame_end(&context);
		SDL_RenderPresent(context.renderer);
		itu_lib_context_frame_timing_update(&context);
	}
}