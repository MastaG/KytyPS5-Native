#include "graphics/picture/framegen/xefg/device.h"

#include <algorithm>
#include <cstring>

namespace Picture::FrameGen::Xefg {
namespace {

#define KYTY_WIN __attribute__((ms_abi))

constexpr int32_t kNo          = static_cast<int32_t>(0x80004001u);
constexpr int32_t kNoInterface = static_cast<int32_t>(0x80004002u);
constexpr int32_t kNoMore      = static_cast<int32_t>(0x887a0002u);

constexpr uint64_t kPlacement = 65536, kPitch = 256;

uint64_t Up(uint64_t v, uint64_t to) {
	return (v + to - 1) / to * to;
}

using Table = std::array<const void*, 64>;
struct Method {
	size_t      at;
	const void* function;
};
#define KYTY_AS(function) reinterpret_cast<const void*>(&function)

KYTY_WIN int32_t Unsupported() {
	return kNo;
}
KYTY_WIN int32_t Fine() {
	return 0;
}
KYTY_WIN uint32_t One() {
	return 1;
}
KYTY_WIN int32_t Query(Object*, const void*, Object** out) {
	*out = nullptr;
	return kNoInterface;
}
KYTY_WIN uint32_t Add(Object* o) {
	return o->references.fetch_add(1, std::memory_order_relaxed) + 1;
}
KYTY_WIN uint32_t Release(Object* o) {
	const uint32_t left = o->references.fetch_sub(1, std::memory_order_acq_rel) - 1;
	if (left == 0) delete o;
	return left;
}
KYTY_WIN int32_t DeviceOf(Object* o, const void*, Object** out) {
	if (out == nullptr) return kNo;
	*out = o->device;
	if (*out == nullptr) return kNo;
	Add(*out);
	return 0;
}

Table MethodsWith(std::initializer_list<Method> given) {
	Table t;
	t.fill(KYTY_AS(Unsupported));
	t[0] = KYTY_AS(Query);
	t[1] = KYTY_AS(Add);
	t[2] = KYTY_AS(Release);
	t[6] = KYTY_AS(Fine);
	t[7] = KYTY_AS(DeviceOf);
	for (const auto& m: given) t[m.at] = m.function;
	return t;
}

Object* New(const Table& methods, Object* device) {
	auto* o    = new Object;
	o->methods = methods.data();
	o->device  = device;
	o->data    = device != nullptr ? device->data : std::make_shared<DeviceData>();
	return o;
}

std::atomic<uint64_t>& Adapter() {
	static std::atomic<uint64_t> ids {0};
	return ids;
}

KYTY_WIN int32_t DescribeAdapter(Object*, uint32_t* out) {
	const uint64_t ids = Adapter().load(std::memory_order_acquire);
	std::memset(out, 0, 76 * sizeof(uint32_t));
	out[64] = static_cast<uint32_t>(ids);
	out[65] = static_cast<uint32_t>(ids >> 32);
	out[74] = 1;
	return 0;
}
KYTY_WIN int32_t AdapterAt(Object*, uint32_t index, Object** out) {
	static const Table methods = MethodsWith({{8, KYTY_AS(DescribeAdapter)}, {10, KYTY_AS(DescribeAdapter)}, {11, KYTY_AS(DescribeAdapter)}});
	if (index != 0) return kNoMore;
	*out = New(methods, nullptr);
	return 0;
}
KYTY_WIN int32_t AdapterOf(Object* o, uint64_t, const void*, Object** out) {
	return AdapterAt(o, 0, out);
}
KYTY_WIN int32_t Factory(const uint32_t* id, Object** out) {
	static const Table methods = MethodsWith({{7, KYTY_AS(AdapterAt)}, {12, KYTY_AS(AdapterAt)}, {26, KYTY_AS(AdapterOf)}});
	if (id == nullptr || out == nullptr || *id != 0x1bc6ea02) return kNo;
	*out = New(methods, nullptr);
	return 0;
}

KYTY_WIN uint64_t* AdapterId(Object*, uint64_t* out) {
	*out = 1;
	return out;
}
KYTY_WIN int32_t Feature(Object*, uint32_t id, uint32_t* out, uint32_t bytes) {
	if (id == 0 && bytes == 60) {
		std::memset(out, 0, 60);
		out[2]  = 2;
		out[4]  = 3;
		out[6]  = 1;
		out[9]  = 40;
		out[14] = 2;
		return 0;
	}
	if (id == 7 && bytes == 4) {
		*out = std::min(*out, 0x66u);
		return 0;
	}
	return kNo;
}

KYTY_WIN uint64_t* HeapStart(Object* o, uint64_t* out) {
	*out = o->index;
	return out;
}
KYTY_WIN int32_t MakeHeap(Object* device, const uint32_t* shape, const void*, Object** out) {
	static const Table methods = MethodsWith({{9, KYTY_AS(HeapStart)}, {10, KYTY_AS(HeapStart)}});
	if (shape[1] > 65536) return kNo;
	auto* o       = New(methods, device);
	auto& views   = device->data->views;
	o->index      = static_cast<uint32_t>(views.size());
	views.resize(views.size() + shape[1], 0);
	*out = o;
	return 0;
}

const Table& Bare() {
	static const Table methods = MethodsWith({});
	return methods;
}
KYTY_WIN int32_t MakeRoot(Object* device, uint32_t, const void*, uint64_t, const void*, Object** out) {
	*out = New(Bare(), device);
	return 0;
}
KYTY_WIN int32_t MakePipeline(Object* device, const uint64_t* shape, const void*, Object** out) {
	const auto*    code  = reinterpret_cast<const uint8_t*>(shape[1]);
	const uint64_t bytes = shape[2];
	if (code == nullptr || bytes == 0 || bytes > (64u << 20u)) return kNo;
	auto kernel = device->data->programs->KernelOf({code, bytes});
	if (kernel == nullptr) return kNo;
	auto* o   = New(Bare(), device);
	o->kernel = std::move(kernel);
	*out      = o;
	return 0;
}

KYTY_WIN ResourceShape* ShapeOf(Object* o, ResourceShape* out) {
	*out = o->shape;
	return out;
}
KYTY_WIN int32_t Map(Object* o, uint32_t, const void*, uint8_t** out) {
	if (o->shape.width > (16u << 20u)) return kNo;
	o->upload.resize(o->shape.width);
	if (out != nullptr) *out = o->upload.data();
	return 0;
}
KYTY_WIN uint64_t AddressOf(Object* o) {
	return uint64_t {o->index} << 32;
}
KYTY_WIN int32_t MakeResource(Object* device, const void*, uint64_t, const ResourceShape* shape, uint32_t, const void*, const void*, Object** out) {
	const ResourceShape s = *shape;
	if ((s.dimension != 1 && s.dimension != 3) || s.width > UINT32_MAX || s.mips != 1) return kNo;
	auto&          tensors = device->data->tensors;
	const uint32_t index   = static_cast<uint32_t>(tensors.size());
	tensors.push_back({static_cast<uint32_t>(s.width), s.height, s.layers, s.format, {}});
	*out = MakeTensor(device, s, index);
	return 0;
}
KYTY_WIN uint64_t* AllocationOf(Object*, uint64_t* out, uint32_t, uint32_t count, const ResourceShape* shapes) {
	uint64_t bytes = 0;
	for (uint32_t i = 0; i < count; i++) {
		const auto& s = shapes[i];
		bytes += Up(s.width * s.height * s.layers * (s.dimension == 1 ? 1 : 16), kPlacement);
	}
	out[0] = bytes;
	out[1] = kPlacement;
	return out;
}
KYTY_WIN int32_t MakeNothing(Object* device, const void*, const void*, Object** out) {
	static const Table methods = MethodsWith({{8, KYTY_AS(Fine)}});
	*out = New(methods, device);
	return 0;
}

void PutView(DeviceData& data, uint64_t at, uint32_t index) {
	if (at < data.views.size()) {
		data.views[at] = index;
	} else {
		data.failed = true;
	}
}
KYTY_WIN void ReadableView(Object* device, Object* resource, const void*, uint64_t at) {
	PutView(*device->data, at, resource != nullptr ? resource->index : 0);
}
KYTY_WIN void WritableView(Object* device, Object* resource, Object*, const void*, uint64_t at) {
	PutView(*device->data, at, resource != nullptr ? resource->index : 0);
}
KYTY_WIN void ConstantView(Object* device, const uint64_t* shape, uint64_t at) {
	if (static_cast<uint32_t>(shape[0]) != 0) {
		device->data->failed = true;
	} else {
		PutView(*device->data, at, static_cast<uint32_t>(shape[0] >> 32));
	}
}
KYTY_WIN void CopyViews(Object* device, uint32_t count, uint64_t to, uint64_t from, uint32_t) {
	auto& d = *device->data;
	if (to > d.views.size() || from > d.views.size() || count > d.views.size() - std::max(to, from)) {
		d.failed = true;
		return;
	}
	std::memmove(d.views.data() + to, d.views.data() + from, size_t {count} * sizeof(uint32_t));
}

KYTY_WIN uint64_t FenceValue(Object* o) {
	return o->fence;
}
KYTY_WIN int32_t SetFence(Object* o, uint64_t value) {
	o->fence = value;
	return 0;
}
KYTY_WIN int32_t SignalFence(Object*, Object* fence, uint64_t value) {
	return SetFence(fence, value);
}
KYTY_WIN int32_t MakeQueue(Object* device, const void*, const void*, Object** out) {
	static const Table methods = MethodsWith({{10, KYTY_AS(Fine)}, {14, KYTY_AS(SignalFence)}});
	*out = New(methods, device);
	return 0;
}
KYTY_WIN int32_t MakeFence(Object* device, uint64_t value, uint32_t, const void*, Object** out) {
	static const Table methods = MethodsWith({{8, KYTY_AS(FenceValue)}, {10, KYTY_AS(SetFence)}});
	*out          = New(methods, device);
	(*out)->fence = value;
	return 0;
}
KYTY_WIN void Footprints(Object*, const ResourceShape* shape, uint32_t, uint32_t, uint64_t base, uint32_t* layout, uint32_t* rows, uint64_t* line, uint64_t* total) {
	const auto     width = static_cast<uint32_t>(shape->width), pitch = static_cast<uint32_t>(Up(width, kPitch));
	const uint32_t values[] {static_cast<uint32_t>(base), static_cast<uint32_t>(base >> 32), shape->format, width, shape->height, 1, pitch};
	if (layout != nullptr) std::memcpy(layout, values, sizeof(values));
	if (rows != nullptr) *rows = shape->height;
	if (line != nullptr) *line = shape->width;
	if (total != nullptr) *total = base + uint64_t {shape->height} * pitch;
}

KYTY_WIN void ResetRoot(Object* o, Object*) {
	o->push.fill(0);
	o->tables.fill(0);
}
KYTY_WIN void SetTable(Object* o, uint32_t i, uint64_t at) {
	if (i < o->tables.size()) o->tables[i] = at;
}
KYTY_WIN void SetConstant(Object* o, uint32_t, uint32_t value, uint32_t at) {
	if (at < o->push.size()) o->push[at] = value;
}
KYTY_WIN void SetConstants(Object* o, uint32_t, uint32_t count, const void* values, uint32_t at) {
	if (values != nullptr && at < o->push.size() && count <= o->push.size() - at) std::memcpy(o->push.data() + at, values, size_t {count} * 4);
}
KYTY_WIN void SetPipeline(Object* o, Object* pipeline) {
	o->kernel = pipeline->kernel;
}
KYTY_WIN void Run(Object* o, uint32_t x, uint32_t y, uint32_t z) {
	auto& d = *o->data;
	if (o->kernel == nullptr) {
		d.failed = true;
		return;
	}
	Dispatch out {.kernel = o->kernel, .groups = {x, y, z}, .views = {}, .push = o->push};
	out.views.reserve(o->kernel->sources.size());
	for (const auto& s: o->kernel->sources) {
		const uint64_t at = s.table < o->tables.size() ? o->tables[s.table] + s.slot : ~uint64_t {0};
		if (at >= d.views.size()) {
			d.failed = true;
			return;
		}
		out.views.push_back({d.views[at], s.array});
	}
	d.work.emplace_back(std::move(out));
}
KYTY_WIN void ClearBuffer(Object* o, uint64_t, uint64_t, Object* resource, const uint32_t* value, uint32_t, const void*) {
	if (*value != 0) {
		o->data->failed = true;
	} else {
		o->data->work.emplace_back(Clear {resource->index});
	}
}
KYTY_WIN void CopyBuffer(Object* o, Object* to, uint64_t at, Object* from, uint64_t start, uint64_t bytes) {
	auto& d = *o->data;
	if (at != 0 || start > from->upload.size() || bytes > from->upload.size() - start || to->index >= d.tensors.size()) {
		d.failed = true;
		return;
	}
	const auto first = from->upload.begin() + static_cast<ptrdiff_t>(start);
	d.tensors[to->index].data.assign(first, first + static_cast<ptrdiff_t>(bytes));
}
KYTY_WIN void CopyTexture(Object* o, Object* const* to, uint32_t, uint32_t, uint32_t, Object* const* from, const void*) {
	constexpr uint32_t kSide = 32, kR8 = 61;
	auto&              d     = *o->data;
	const auto&        bytes = (*from)->upload;
	if ((*to)->index >= d.tensors.size()) {
		d.failed = true;
		return;
	}
	auto& t = d.tensors[(*to)->index];
	if (t.width != kSide || t.height != kSide || t.format != kR8 || bytes.size() != kSide * kPitch) {
		d.failed = true;
		return;
	}
	t.data.resize(size_t {kSide} * kSide);
	for (size_t y = 0; y < kSide; y++) std::memcpy(t.data.data() + y * kSide, bytes.data() + y * kPitch, kSide);
}

KYTY_WIN int32_t MakeList(Object* device, uint32_t, uint32_t, Object*, Object*, const void*, Object** out) {
	*out = MakeCommandList(device);
	return 0;
}

} // namespace

Object* MakeCommandList(Object* device) {
	static const Table methods = MethodsWith({{8, KYTY_AS(Fine)},
	                                          {9, KYTY_AS(Fine)},
	                                          {10, KYTY_AS(Fine)},
	                                          {14, KYTY_AS(Run)},
	                                          {15, KYTY_AS(CopyBuffer)},
	                                          {16, KYTY_AS(CopyTexture)},
	                                          {25, KYTY_AS(SetPipeline)},
	                                          {26, KYTY_AS(Fine)},
	                                          {28, KYTY_AS(Fine)},
	                                          {29, KYTY_AS(ResetRoot)},
	                                          {31, KYTY_AS(SetTable)},
	                                          {33, KYTY_AS(SetConstant)},
	                                          {35, KYTY_AS(SetConstants)},
	                                          {49, KYTY_AS(ClearBuffer)},
	                                          {56, KYTY_AS(Fine)},
	                                          {57, KYTY_AS(Fine)},
	                                          {58, KYTY_AS(Fine)}});
	return New(methods, device);
}

Object* MakeTensor(Object* device, const ResourceShape& shape, uint32_t index) {
	static const Table methods = MethodsWith({{8, KYTY_AS(Map)}, {9, KYTY_AS(Fine)}, {10, KYTY_AS(ShapeOf)}, {11, KYTY_AS(AddressOf)}});
	auto*              o       = New(methods, device);
	o->shape                   = shape;
	o->index                   = index;
	return o;
}

Object* MakeDevice(const Programs& programs) {
	static const Table methods = MethodsWith({{7, KYTY_AS(One)},
	                                          {8, KYTY_AS(MakeQueue)},
	                                          {9, KYTY_AS(MakeNothing)},
	                                          {11, KYTY_AS(MakePipeline)},
	                                          {12, KYTY_AS(MakeList)},
	                                          {13, KYTY_AS(Feature)},
	                                          {14, KYTY_AS(MakeHeap)},
	                                          {15, KYTY_AS(One)},
	                                          {16, KYTY_AS(MakeRoot)},
	                                          {17, KYTY_AS(ConstantView)},
	                                          {18, KYTY_AS(ReadableView)},
	                                          {19, KYTY_AS(WritableView)},
	                                          {24, KYTY_AS(CopyViews)},
	                                          {25, KYTY_AS(AllocationOf)},
	                                          {27, KYTY_AS(MakeResource)},
	                                          {28, KYTY_AS(MakeNothing)},
	                                          {29, KYTY_AS(MakeResource)},
	                                          {36, KYTY_AS(MakeFence)},
	                                          {37, KYTY_AS(Fine)},
	                                          {38, KYTY_AS(Footprints)},
	                                          {43, KYTY_AS(AdapterId)}});
	auto*              o       = New(methods, nullptr);
	o->data->programs          = &programs;
	o->data->views.push_back(0);
	o->data->tensors.resize(kExternals);
	return o;
}

void LetGo(Object* object) {
	if (object != nullptr) Release(object);
}

const void* FactoryFunction() {
	return KYTY_AS(Factory);
}

void TellAdapter(uint32_t vendor, uint32_t device) {
	Adapter().store(vendor | (uint64_t {device} << 32), std::memory_order_release);
}

#undef KYTY_AS

} // namespace Picture::FrameGen::Xefg
