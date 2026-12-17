import hashlib

class BBAWriter:
	def __init__(self, f):
		self.f = f
		# a label's block runs to the next label; duplicate blocks are written once and shared
		self._block = None       # label and lines of the current block
		self._pool = dict()      # content hash -> label
		self._alias = dict()     # skipped label -> shared label
		self._referenced = set() # already referenced, so must be written
	def _emit(self, s):
		if self._block is not None:
			self._block.append(s)
		else:
			print(s, file=self.f)
	def _end_block(self):
		block, self._block = self._block, None
		if block is None:
			return
		label, lines = block[0], block[1:]
		key = hashlib.md5("\n".join(lines).encode()).digest()
		if key in self._pool and label not in self._referenced:
			self._alias[label] = self._pool[key]
		else:
			self._pool.setdefault(key, label)
			print(f"label {label}", file=self.f)
			for l in lines:
				print(l, file=self.f)
	def pre(self, s):
		self._emit(f"pre {s}")
	def post(self, s):
		self._emit(f"post {s}")
	def push(self, s):
		self._emit(f"push {s}")
	def ref(self, r, comment=""):
		r = self._alias.get(r, r)
		self._referenced.add(r)
		self._emit(f"ref {r} {comment}")
	def slice(self, r, size, comment=""):
		self.ref(r, comment)
		self._emit(f"u32 {size}")
	def str(self, s, comment=""):
		self._emit(f"str |{s}| {comment}")
	def label(self, s):
		self._end_block()
		self._block = [s]
	def u8(self, n, comment=""):
		assert isinstance(n, int), n
		self._emit(f"u8 {n} {comment}")
	def u16(self, n, comment=""):
		assert isinstance(n, int), n
		self._emit(f"u16 {n} {comment}")
	def u32(self, n, comment=""):
		assert isinstance(n, int), n
		self._emit(f"u32 {n} {comment}")
	def pop(self):
		self._end_block()
		self._emit("pop")
