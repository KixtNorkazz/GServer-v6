#include <list>
#include <vector>
#include <string>
#include <cctype>
#include <memory>
#include <cassert>
#include <algorithm>
#include <algorithm>
#include <unordered_map>

#include "ast/ast.h"
#include "ast/Gs1Events.h"
#include "visitors/FunctionInspectVisitor.h"
#include "compiler/GS2CompilerVisitor.h"
#include "parser/Parser.h"

opcode::Opcode getExpressionOpCode(ExpressionOp op)
{
	switch (op)
	{
		case ExpressionOp::Plus: return opcode::Opcode::OP_ADD;
		case ExpressionOp::Minus: return opcode::Opcode::OP_SUB;
		case ExpressionOp::Multiply: return opcode::Opcode::OP_MUL;
		case ExpressionOp::Divide: return opcode::Opcode::OP_DIV;
		case ExpressionOp::Mod: return opcode::Opcode::OP_MOD;
		case ExpressionOp::Pow: return opcode::Opcode::OP_POW;
		case ExpressionOp::BitwiseAnd: return opcode::Opcode::OP_BWA;
		case ExpressionOp::BitwiseOr: return opcode::Opcode::OP_BWO;
		case ExpressionOp::BitwiseXor: return opcode::Opcode::OP_BWX;
		case ExpressionOp::BitwiseLeftShift: return opcode::Opcode::OP_BW_LEFTSHIFT;
		case ExpressionOp::BitwiseRightShift: return opcode::Opcode::OP_BW_RIGHTSHIFT;
		case ExpressionOp::BitwiseInvert: return opcode::Opcode::OP_BWI;
		case ExpressionOp::Assign: return opcode::Opcode::OP_ASSIGN;
		case ExpressionOp::Equal: return opcode::Opcode::OP_EQ;
		case ExpressionOp::NotEqual: return opcode::Opcode::OP_NEQ;
		case ExpressionOp::LessThan: return opcode::Opcode::OP_LT;
		case ExpressionOp::LessThanOrEqual: return opcode::Opcode::OP_LTE;
		case ExpressionOp::GreaterThan: return opcode::Opcode::OP_GT;
		case ExpressionOp::GreaterThanOrEqual: return opcode::Opcode::OP_GTE;

		case ExpressionOp::PlusAssign: return opcode::Opcode::OP_ADD;
		case ExpressionOp::MinusAssign: return opcode::Opcode::OP_SUB;
		case ExpressionOp::MultiplyAssign: return opcode::Opcode::OP_MUL;
		case ExpressionOp::ModAssign: return opcode::Opcode::OP_MOD;
		case ExpressionOp::DivideAssign: return opcode::Opcode::OP_DIV;
		case ExpressionOp::ConcatAssign: return opcode::Opcode::OP_JOIN;
		case ExpressionOp::BitwiseLeftShiftAssign: return opcode::Opcode::OP_BW_LEFTSHIFT;
		case ExpressionOp::BitwiseRightShiftAssign: return opcode::Opcode::OP_BW_RIGHTSHIFT;

		case ExpressionOp::UnaryMinus: return opcode::Opcode::OP_UNARYSUB;
		case ExpressionOp::UnaryNot: return opcode::Opcode::OP_NOT;
		case ExpressionOp::Increment: return opcode::Opcode::OP_INC;
		case ExpressionOp::Decrement: return opcode::Opcode::OP_DEC;

		default: return opcode::Opcode::OP_NONE;
	}
}

GS2CompilerVisitor::GS2CompilerVisitor(ParserContext & context, GS2BuiltInFunctions & builtin)
	: parserContext(context), builtIn(builtin),
	_isCopyAssignment(false), _isInlineConditional(true), _isInsideExpression(false), _newObjectCount(0)
{
	fail_label = success_label = exit_label = createLabel();
	break_label = continue_label = 0;
}

GS2CompilerVisitor::label_id GS2CompilerVisitor::createLabel()
{
	static label_id counter = 0;
	auto id = ++counter;
	return id;
}

void GS2CompilerVisitor::writeLabels()
{
	for (const auto& [label, locs] : label_locs)
	{
		if (label == exit_label)
			continue;

		auto label_iter = label_addr.find(label);
		if (label_iter != label_addr.end())
		{
			auto write_addr = label_iter->second;

			for (const auto& loc : locs)
			{
				byteCode.emit(short(write_addr), loc);
			}
		}
	}
}

void GS2CompilerVisitor::Visit(Node *node)
{
	std::string errorMsg = std::format("unimplemented node type {}", node->NodeType());
	parserContext.addError({ ErrorLevel::E_ERROR, GS2CompilerError::ErrorCategory::Compiler, errorMsg });

#ifdef DBGEMITTERS
	fprintf(stderr, "%s\n", errorMsg.c_str());

	#ifdef _WIN32
		system("pause");
	#endif
	exit(1);
#endif
}

void GS2CompilerVisitor::Visit(StatementBlock *node)
{
   for (const auto& n : node->statements)
	{
		assert(n != nullptr);
		n->visit(this);
	}
}

static bool isDefaultParam(ExpressionNode *arg)
{
	return arg != nullptr && arg->NodeType() == ExpressionBinaryOpNode::NodeName && static_cast<ExpressionBinaryOpNode *>(arg)->op == ExpressionOp::Assign;
}

static std::string lowerName(std::string s)
{
	for (auto& ch : s) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	return s;
}

void GS2CompilerVisitor::collectFunctionDefaults(StatementBlock *root)
{
	if (root == nullptr)
		return;
	for (auto *stmt : root->statements)
	{
		if (stmt == nullptr)
			continue;
		if (stmt->NodeType() == StatementBlock::NodeName)
			collectFunctionDefaults(static_cast<StatementBlock *>(stmt));
		else if (stmt->NodeType() == StatementFnDeclNode::NodeName)
		{
			auto *fn = static_cast<StatementFnDeclNode *>(stmt);
			if ((fn->objectName == nullptr || fn->objectName->empty()) && fn->ident != nullptr
				&& std::any_of(fn->args.begin(), fn->args.end(), [](ExpressionNode *a) { return isDefaultParam(a); }))
				_fnDefaults[lowerName(*fn->ident)] = fn;
			collectFunctionDefaults(fn->stmtBlock);
		}
	}
}

void GS2CompilerVisitor::Visit(StatementFnDeclNode *node)
{
#ifdef DBGEMITTERS
	printf("Declare function: %s\n", node->ident->c_str());
#endif

	size_t jmpLoc = 0;

	if (node->emit_prejump)
	{
		byteCode.emit(opcode::OP_SET_INDEX);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0)); // replaced with jump index to last opcode
		jmpLoc = byteCode.getBytecodePos();
	}

	bool is_universe = false;
	std::string funcName;
	if (node->pub)
		funcName.append("public.");

	if (node->objectName && !node->objectName->empty())
	{
		if (node->objectName->length() == 8 && *node->objectName == "universe")
			is_universe = true;

		funcName.append(*node->objectName).append(".");
	}
	funcName.append(*node->ident);

	if (is_universe)
	{
		std::string funcNameUni;
		if (node->pub)
			funcNameUni.append("public.");

		funcNameUni.append(*node->ident).append(",").append(funcName);
		std::swap(funcName, funcNameUni);
	}

	byteCode.addFunction(funcName, byteCode.getOpIndex(), 0);

	{
		byteCode.emit(opcode::OP_TYPE_ARRAY);

		for (auto it = node->args.rbegin(); it != node->args.rend(); ++it)
		{
			assert(*it != nullptr);

			if (isDefaultParam(*it))
				static_cast<ExpressionBinaryOpNode *>(*it)->left->visit(this);
			else
				(*it)->visit(this);
		}

		byteCode.emit(opcode::OP_FUNC_PARAMS_END);
	}

	byteCode.emit(opcode::OP_JMP);

	// Found plenty of examples of OP_CMD_CALL being excluded, none of the functions
	// that excluded the opcode had function calls so we are replicating that behavior
	{
		FunctionInspectVisitor funcVisitor;
		funcVisitor.Visit(node->stmtBlock);

		if (funcVisitor.foundFunctionCall)
			byteCode.emit(opcode::OP_CMD_CALL);
	}

	{
		const std::string outerEvent = _gs1Event;
		_gs1Event = node->gs1Event;
		node->stmtBlock->visit(this);
		_gs1Event = outerEvent;
	}

	// if our last op was a return statement, we can skip writing a duplicate
	// return statement at the end of the function
	if (byteCode.getLastOp() != opcode::OP_RET)
	{
		byteCode.emit(opcode::OP_TYPE_NUMBER);
		byteCode.emitDynamicNumber(0);
		byteCode.emit(opcode::OP_RET);
	}

	if (jmpLoc != 0)
		byteCode.emit(short(byteCode.getOpIndex()), jmpLoc - 2);
}

void GS2CompilerVisitor::Visit(ExpressionTernaryOpNode *node)
{
	node->condition->visit(this);

	label_id save_labels[] = { success_label, fail_label };

	auto new_fail_label = createLabel();
	auto new_success_label = createLabel();

	{
		fail_label = new_fail_label;
		success_label = new_success_label;

		// Convert the result of the expression to a number since this
		// value will be used for the following if () stmt
		if (!IsBooleanReturningOp(byteCode.getLastOp()))
			byteCode.emitConversionOp(node->condition->expressionType(), ExpressionType::EXPR_NUMBER);

		byteCode.emit(opcode::OP_IF);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));
		addLocation(new_fail_label, byteCode.getBytecodePos() - 2);

		node->leftExpr->visit(this);

		// set the continue position to the right-hand expression, skipping
		// over the jump on the left-hand expression
		setLocation(new_fail_label, byteCode.getOpIndex() + 1);
	}

	// emit a jump to the end of this else block for the previous if-block
	byteCode.emit(opcode::OP_SET_INDEX);
	byteCode.emit(char(0xF4));
	byteCode.emit(short(0));
	addLocation(new_success_label, byteCode.getBytecodePos() - 2);

	node->rightExpr->visit(this);
	setLocation(new_success_label, byteCode.getOpIndex());

	success_label = save_labels[0];
	fail_label = save_labels[1];
}

void GS2CompilerVisitor::emitTargetValue(ExpressionNode *left)
{
	ExpressionNode *last = left->NodeType() == ExpressionPostfixNode::NodeName ? static_cast<ExpressionPostfixNode *>(left)->nodes.back() : nullptr;
	const bool leftWas = left->isAssignment, lastWas = last ? last->isAssignment : false;
	left->isAssignment = false;
	if (last) last->isAssignment = false;
	left->visit(this);
	left->isAssignment = leftWas;
	if (last) last->isAssignment = lastWas;
}

static bool assignmentValueUsed(ExpressionBinaryOpNode *node)
{
	return node->parent && node->parent->NodeType() == ExpressionBinaryOpNode::NodeName && static_cast<ExpressionBinaryOpNode *>(node->parent)->right == node;
}

static bool assignmentIsArgument(ExpressionBinaryOpNode *node)
{
	auto *call = node->parent && node->parent->NodeType() == ExpressionFnCallNode::NodeName ? static_cast<ExpressionFnCallNode *>(node->parent) : nullptr;
	return call && std::find(call->args.begin(), call->args.end(), node) != call->args.end();
}

static bool assignmentIsReturned(ExpressionBinaryOpNode *node)
{
	return node->parent && node->parent->NodeType() == StatementReturnNode::NodeName && static_cast<StatementReturnNode *>(node->parent)->expr == node;
}

void GS2CompilerVisitor::emitCompoundOldValue(ExpressionNode *left)
{
	const auto type = left->expressionType();
	if (type != ExpressionType::EXPR_ARRAY && type != ExpressionType::EXPR_MULTIARRAY)
	{
		byteCode.emit(opcode::Opcode::OP_COPY_LAST_OP);
		return;
	}
	emitTargetValue(left);
}

void GS2CompilerVisitor::Visit(ExpressionBinaryOpNode *node)
{
	if (!_gs1Event.empty() && node->op == ExpressionOp::Assign)
	{
		ExpressionNode *target = node->left;
		if (target && target->NodeType() == ExpressionPostfixNode::NodeName && static_cast<ExpressionPostfixNode *>(target)->nodes.size() == 1)
			target = static_cast<ExpressionPostfixNode *>(target)->nodes.front();
		if (target && target->NodeType() == ExpressionIdentifierNode::NodeName)
		{
			std::string low = *static_cast<ExpressionIdentifierNode *>(target)->val;
			for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			if (low == "timeout")
			{
				static std::string sSetTimer = "settimer";
				auto *args = new std::vector<ExpressionNode *>{node->right};
				auto *call = new ExpressionFnCallNode(new ExpressionIdentifierNode(&sSetTimer), nullptr, args);
				auto *postfix = new ExpressionPostfixNode(call);
				postfix->parent = node->parent;
				call->parent = postfix;
				node->right->parent = call;
				postfix->visit(this);
				return;
			}
		}
	}

	if (node->op == ExpressionOp::LogicalAnd || node->op == ExpressionOp::LogicalOr)
	{
		label_id save_labels[] = { fail_label, success_label };

		bool isFirstBinaryExpr = !_isInsideExpression;
		if (isFirstBinaryExpr)
		{
			_isInsideExpression = true;

			// If its a conditional expression we need to create new jump labels which leads
			// to OP_INLINE_CONDITIONAL emitted at the end of the first binary expression
			if (_isInlineConditional)
				success_label = fail_label = createLabel();
		}

		auto tmp_success_label = success_label;
		auto tmp_fail_label = fail_label;
		bool is_inline_cond = _isInlineConditional;

		if (node->op == ExpressionOp::LogicalAnd)
		{
			auto new_success_label = createLabel();
			success_label = new_success_label;

			node->left->visit(this);
			byteCode.emitConversionOp(node->left->expressionType(), ExpressionType::EXPR_NUMBER);

			setLocation(new_success_label, byteCode.getOpIndex());
			success_label = tmp_success_label;
			fail_label = tmp_fail_label;

			if (is_inline_cond)
			{
				byteCode.emit(opcode::OP_AND);
				byteCode.emit(char(0xF4));
				byteCode.emit(short(0));
				addLocation(fail_label, byteCode.getBytecodePos() - 2);
			}
			else
			{
				byteCode.emit(opcode::OP_IF);
				byteCode.emit(char(0xF4));
				byteCode.emit(short(0));
				addLocation(fail_label, byteCode.getBytecodePos() - 2);
			}

			node->right->visit(this);
			byteCode.emitConversionOp(node->right->expressionType(), ExpressionType::EXPR_NUMBER);
		}
		else if (node->op == ExpressionOp::LogicalOr)
		{
			auto new_fail_label = createLabel();
			fail_label = new_fail_label;

			node->left->visit(this);
			byteCode.emitConversionOp(node->left->expressionType(), ExpressionType::EXPR_NUMBER);

			byteCode.emit(opcode::OP_OR);
			byteCode.emit(char(0xF4));
			byteCode.emit(short(0));
			addLocation(success_label, byteCode.getBytecodePos() - 2);

			setLocation(new_fail_label, byteCode.getOpIndex());
			auto success_label_copy = success_label;
			success_label = tmp_success_label;
			fail_label = tmp_fail_label;

			node->right->visit(this);
			byteCode.emitConversionOp(node->right->expressionType(), ExpressionType::EXPR_NUMBER);
		}

		if (isFirstBinaryExpr)
		{
			setLocation(tmp_success_label, byteCode.getOpIndex());

			fail_label = save_labels[0];
			success_label = save_labels[1];
			_isInsideExpression = false;

			if (is_inline_cond)
				byteCode.emit(opcode::Opcode::OP_INLINE_CONDITIONAL);
		}
		else
		{
			success_label = tmp_success_label;
			fail_label = tmp_fail_label;
		}

		return;
	}

	switch (node->op)
	{
		case ExpressionOp::Plus:
		case ExpressionOp::Minus:
		case ExpressionOp::Multiply:
		case ExpressionOp::Divide:
		case ExpressionOp::Mod:
		case ExpressionOp::Pow:
		case ExpressionOp::BitwiseAnd:
		case ExpressionOp::BitwiseOr:
		case ExpressionOp::BitwiseXor:
		case ExpressionOp::BitwiseLeftShift:
		case ExpressionOp::BitwiseRightShift:
		case ExpressionOp::LessThan:
		case ExpressionOp::LessThanOrEqual:
		case ExpressionOp::GreaterThan:
		case ExpressionOp::GreaterThanOrEqual:
		{
			node->left->visit(this);
			byteCode.emitConversionOp(node->left->expressionType(), ExpressionType::EXPR_NUMBER);
			node->right->visit(this);
			byteCode.emitConversionOp(node->right->expressionType(), ExpressionType::EXPR_NUMBER);

			auto opCode = getExpressionOpCode(node->op);
			assert(opCode != opcode::Opcode::OP_NONE);

			byteCode.emit(opCode);
			return;
		}

		case ExpressionOp::Equal:
		case ExpressionOp::NotEqual:
		{
			node->left->visit(this);
			node->right->visit(this);

			auto opCode = getExpressionOpCode(node->op);
			assert(opCode != opcode::Opcode::OP_NONE);

			byteCode.emit(opCode);
			return;
		}

		case ExpressionOp::PlusAssign:
		case ExpressionOp::MinusAssign:
		case ExpressionOp::MultiplyAssign:
		case ExpressionOp::DivideAssign:
		case ExpressionOp::ModAssign:
		case ExpressionOp::BitwiseLeftShiftAssign:
		case ExpressionOp::BitwiseRightShiftAssign:
		{
			_isCopyAssignment = false;
			// Visit left operand, and copy it. Cast to number for operation
			node->left->visit(this);
			emitCompoundOldValue(node->left);
			byteCode.emitConversionOp(node->left->expressionType(), ExpressionType::EXPR_NUMBER);

			// Visit right operand
			node->right->visit(this);
			byteCode.emitConversionOp(node->right->expressionType(), ExpressionType::EXPR_NUMBER);

			// Emit the operation sign ('+', '-', '*', '/')
			auto opCode = getExpressionOpCode(node->op);
			assert(opCode != opcode::Opcode::OP_NONE);
			byteCode.emit(opCode);

			// Special assignment operators for array/multi-dimensional arrays
			auto exprType = node->left->expressionType();
			if (exprType == ExpressionType::EXPR_ARRAY)
				opCode = opcode::Opcode::OP_ARRAY_ASSIGN;
			else if (exprType == ExpressionType::EXPR_MULTIARRAY)
				opCode = opcode::Opcode::OP_ARRAY_MULTIDIM_ASSIGN;
			else
				opCode = opcode::OP_ASSIGN;

			byteCode.emit(opCode);
			if (assignmentValueUsed(node) || assignmentIsReturned(node))
				emitTargetValue(node->left);
			return;
		}

		case ExpressionOp::ConcatAssign:
		{
			_isCopyAssignment = false;
			node->left->visit(this);
			emitCompoundOldValue(node->left);
			byteCode.emitConversionOp(node->left->expressionType(), ExpressionType::EXPR_STRING);

			auto opCode = getExpressionOpCode(node->op);
			assert(opCode == opcode::Opcode::OP_JOIN);

			node->right->visit(this);
			byteCode.emitConversionOp(node->right->expressionType(), ExpressionType::EXPR_STRING);
			byteCode.emit(opCode);

			// Special assignment operators for array/multi-dimensional arrays
			auto exprType = node->left->expressionType();
			if (exprType == ExpressionType::EXPR_ARRAY)
				opCode = opcode::Opcode::OP_ARRAY_ASSIGN;
			else if (exprType == ExpressionType::EXPR_MULTIARRAY)
				opCode = opcode::Opcode::OP_ARRAY_MULTIDIM_ASSIGN;
			else
				opCode = opcode::OP_ASSIGN;

			byteCode.emit(opCode);
			if (assignmentValueUsed(node) || assignmentIsReturned(node))
				emitTargetValue(node->left);
			return;
		}

		case ExpressionOp::Assign:
		{
			node->left->visit(this);

			// if the parent, and the next node are both assignments we need to
			// copy the value on the top of the stack before the next assignment op
			{
				if (_isCopyAssignment)
				{
					byteCode.emit(opcode::OP_COPY_LAST_OP);
					_isCopyAssignment = false;
				}

				if (node->right->isAssignment)
					_isCopyAssignment = true;
			}

			opcode::Opcode opCode;
			if (node->op != ExpressionOp::Assign)
			{
				opCode = opcode::Opcode::OP_ASSIGN;
				byteCode.emit(getExpressionOpCode(node->op));
			}
			else
			{
				opCode = getExpressionOpCode(node->op);
				assert(opCode != opcode::Opcode::OP_NONE);
			}

			node->right->visit(this);

			// Special assignment operators for array/multi-dimensional arrays
			auto exprType = node->left->expressionType();
			if (exprType == ExpressionType::EXPR_ARRAY)
				opCode = opcode::Opcode::OP_ARRAY_ASSIGN;
			else if (exprType == ExpressionType::EXPR_MULTIARRAY)
				opCode = opcode::Opcode::OP_ARRAY_MULTIDIM_ASSIGN;

			byteCode.emit(opCode);
			if (assignmentIsArgument(node) || assignmentIsReturned(node))
				emitTargetValue(node->left);
			return;
		}
	}

	std::string errorMsg = std::format("Undefined opcode in BinaryExpression {}: {} {}", static_cast<int>(node->op), std::string{ExpressionOpToString(node->op)}, node->toString());
	parserContext.addError({ ErrorLevel::E_ERROR, GS2CompilerError::ErrorCategory::Compiler, std::move(errorMsg) });
}

void GS2CompilerVisitor::Visit(ExpressionUnaryOpNode* node)
{
	// If the expression is a constant, we can apply the negative now to the expression
	if (node->op == ExpressionOp::UnaryMinus)
	{
		auto nodeType = node->expr->NodeType();

		if (nodeType == ExpressionIntegerNode::NodeName)
		{
			auto underlying_node = reinterpret_cast<ExpressionIntegerNode *>(node->expr);
			const auto original = underlying_node->val;
			underlying_node->val = -original;
			underlying_node->visit(this);
			underlying_node->val = original;
			return;
		}
		else if (nodeType == ExpressionNumberNode::NodeName)
		{
			auto underlying_node = reinterpret_cast<ExpressionNumberNode *>(node->expr);
			std::string* shared = underlying_node->val;
			std::string negated = (!shared->empty() && shared->front() == '-') ? shared->substr(1) : "-" + *shared;
			underlying_node->val = &negated;
			underlying_node->visit(this);
			underlying_node->val = shared;
			return;
		}
	}

	auto temp_inlinecond = _isInlineConditional;
	label_id save_labels[] = { success_label, fail_label, 0 };

	bool isFirstBinaryExpr = !_isInsideExpression;
	if (isFirstBinaryExpr)
	{
		_isInsideExpression = true;
		_isInlineConditional = true;

		save_labels[2] = createLabel();
		success_label = fail_label = save_labels[2];
	}

	node->expr->visit(this);

	if (isFirstBinaryExpr)
	{
		_isInsideExpression = false;
		_isInlineConditional = temp_inlinecond;

		success_label = save_labels[0];
		fail_label = save_labels[1];

		setLocation(save_labels[2], byteCode.getOpIndex());
	}

	if (node->opFirst)
	{
		switch (node->op)
		{
			case ExpressionOp::Increment:
			case ExpressionOp::Decrement:
			{
				auto opCode = getExpressionOpCode(node->op);
				assert(opCode != opcode::Opcode::OP_NONE);

				byteCode.emit(opCode);
				if (node->opUnused)
					byteCode.emit(opcode::OP_INDEX_DEC);

				return;
			}

			case ExpressionOp::UnaryMinus:
			case ExpressionOp::UnaryNot:
			case ExpressionOp::BitwiseInvert:
			{
				auto opCode = getExpressionOpCode(node->op);
				assert(opCode != opcode::Opcode::OP_NONE);

				if (!IsBooleanReturningOp(byteCode.getLastOp()))
					byteCode.emitConversionOp(node->expr->expressionType(), ExpressionType::EXPR_NUMBER);

				byteCode.emit(opCode);
				return;
			}

			case ExpressionOp::Plus:
			{
				auto opCode = getExpressionOpCode(node->op);
				assert(opCode != opcode::Opcode::OP_NONE);

				if (!IsBooleanReturningOp(byteCode.getLastOp()))
					byteCode.emitConversionOp(node->expr->expressionType(), ExpressionType::EXPR_NUMBER);

				byteCode.emit(opCode);
				return;
			}

			case ExpressionOp::UnaryStringCast:
			{
				byteCode.emit(opcode::OP_CONV_TO_STRING);

				// need to test to see if this should always be emitted here, or in postfixnode
				if (node->expr->expressionType() == ExpressionType::EXPR_ARRAY)
					byteCode.emit(opcode::OP_MEMBER_ACCESS);

				return;
			}
		}
	}
	else
	{
		switch (node->op)
		{
			case ExpressionOp::Increment:
			case ExpressionOp::Decrement:
			{
				auto opCode = getExpressionOpCode(node->op);
				assert(opCode != opcode::Opcode::OP_NONE);

				// TODO(joey): need to fix
				byteCode.emit(opcode::OP_COPY_LAST_OP);
				byteCode.emit(opcode::OP_CONV_TO_FLOAT);
				byteCode.emit(opcode::OP_SWAP_LAST_OPS);
				byteCode.emit(opCode);
				byteCode.emit(opcode::OP_INDEX_DEC);
				return;
			}
		}
	}

	std::string errorMsg = std::format("Undefined opcode in UnaryExpression {}: {}", static_cast<int>(node->op), ExpressionOpToString(node->op));
	parserContext.addError({ ErrorLevel::E_ERROR, GS2CompilerError::ErrorCategory::Compiler, std::move(errorMsg) });
}

void GS2CompilerVisitor::Visit(ExpressionStrConcatNode *node)
{
	node->left->visit(this);
	byteCode.emitConversionOp(node->left->expressionType(), ExpressionType::EXPR_STRING);

	switch (node->sep)
	{
		case ' ':
		case '\t':
		case '\n':
			auto id = byteCode.getStringConst(std::string(1, node->sep));
			byteCode.emit(opcode::OP_TYPE_STRING);
			byteCode.emitDynamicNumberUnsigned(id);

			byteCode.emit(opcode::OP_JOIN);
			break;
	}

	node->right->visit(this);
	byteCode.emitConversionOp(node->right->expressionType(), ExpressionType::EXPR_STRING);

	byteCode.emit(opcode::OP_JOIN);
}

void GS2CompilerVisitor::Visit(ExpressionCastNode* node)
{
	node->expr->visit(this);

	switch (node->type)
	{
		case ExpressionCastNode::CastType::INTEGER:
			byteCode.emitConversionOp(node->expr->expressionType(), ExpressionType::EXPR_NUMBER);
			byteCode.emit(opcode::OP_INT);
			break;

		case ExpressionCastNode::CastType::FLOAT:
			byteCode.emit(opcode::OP_CONV_TO_FLOAT);
			break;

		case ExpressionCastNode::CastType::STRING:
			byteCode.emit(opcode::OP_CONV_TO_STRING);
			break;

		case ExpressionCastNode::CastType::TRANSLATION:
			byteCode.emitConversionOp(node->expr->expressionType(), ExpressionType::EXPR_STRING);
			byteCode.emit(opcode::OP_TRANSLATE);
			break;
	}
}

void GS2CompilerVisitor::Visit(ExpressionArrayIndexNode *node)
{
	for (const auto& expr : node->exprList)
	{
		expr->visit(this);
		byteCode.emitConversionOp(expr->expressionType(), ExpressionType::EXPR_NUMBER);
	}

	if (!node->isAssignment)
	{
		if (node->expressionType() == ExpressionType::EXPR_MULTIARRAY)
			byteCode.emit(opcode::OP_ARRAY_MULTIDIM);
		else
			byteCode.emit(opcode::OP_ARRAY);
	}
}

void GS2CompilerVisitor::Visit(ExpressionInOpNode *node)
{
	// expr in |lower, higher|
	// expr in obj - obj = lower

	node->expr->visit(this);
	node->lower->visit(this);

	if (node->higher)
	{
		byteCode.emitConversionOp(node->lower->expressionType(), ExpressionType::EXPR_NUMBER);
		node->higher->visit(this);
		byteCode.emitConversionOp(node->higher->expressionType(), ExpressionType::EXPR_NUMBER);

		byteCode.emit(opcode::OP_IN_RANGE);
	}
	else
	{
		byteCode.emitConversionOp(node->lower->expressionType(), ExpressionType::EXPR_OBJECT);
		byteCode.emit(opcode::OP_IN_OBJ);
	}
}

void GS2CompilerVisitor::Visit(ExpressionConstantNode *node)
{
	switch (node->type)
	{
		case ExpressionConstantNode::ConstantType::TRUE_T:
			byteCode.emit(opcode::OP_TYPE_TRUE);
			break;

		case ExpressionConstantNode::ConstantType::FALSE_T:
			byteCode.emit(opcode::OP_TYPE_FALSE);
			break;

		case ExpressionConstantNode::ConstantType::NULL_T:
			byteCode.emit(opcode::OP_TYPE_NULL);
			break;
	}
}

void GS2CompilerVisitor::Visit(ExpressionIdentifierNode *node)
{
	if (node->checkForReservedIdents && !node->isAssignment && !node->val->empty() && (*node->val)[0] == '#')
	{
		const std::string code = node->val->substr(1);
		static const std::unordered_map<std::string, std::string> codes = {
			{"c", "chat"}, {"a", "account"}, {"n", "nick"}, {"g", "guild"}, {"m", "ani"},
			{"1", "swordimg"}, {"2", "shieldimg"}, {"3", "headimg"}, {"5", "horseimg"}, {"8", "bodyimg"}};
		static std::string sPlayer = "player", sColors = "colors";
		static std::unordered_map<std::string, std::unique_ptr<std::string>> names;
		auto name = [&](const std::string& n) -> std::string * {
			auto& slot = names[n];
			if (!slot) slot = std::make_unique<std::string>(n);
			return slot.get();
		};
		auto *path = new ExpressionPostfixNode(new ExpressionIdentifierNode(&sPlayer));
		if (const auto it = codes.find(code); it != codes.end())
		{
			path->addNode(new ExpressionIdentifierNode(name(it->second)));
			path->visit(this);
			return;
		}
		if (code == "L")
		{
			static std::string sLevel = "level", sName = "name";
			path->addNode(new ExpressionIdentifierNode(&sLevel));
			path->addNode(new ExpressionIdentifierNode(&sName));
			path->visit(this);
			return;
		}
		if (code.size() == 2 && code[0] == 'C' && std::isdigit(static_cast<unsigned char>(code[1])))
		{
			path->addNode(new ExpressionIdentifierNode(&sColors));
			path->addNode(new ExpressionArrayIndexNode(new std::vector<ExpressionNode *>{new ExpressionIntegerNode(code[1] - '0')}));
			path->visit(this);
			return;
		}
		if (code == "f" || code == "F")
		{
			ExpressionIdentifierNode id(name(code == "f" ? "image" : "level"));
			id.visit(this);
			return;
		}
		if (code == "W" || code == "w" || code == "S")
		{
			path->addNode(new ExpressionIdentifierNode(name(code == "S" ? "sword" : "weapon")));
			path->addNode(new ExpressionIdentifierNode(name(code == "W" ? "image" : code == "w" ? "name" : "script")));
			path->visit(this);
			return;
		}
		if (code == "D" || code == "E")
		{
			ExpressionFnCallNode call(new ExpressionIdentifierNode(name(code == "D" ? "downloadfile" : "emoticonchar")), nullptr, new std::vector<ExpressionNode *>());
			call.visit(this);
			return;
		}
		if (code.size() == 2 && code[0] == 'P' && code[1] >= '1' && code[1] <= '9')
		{
			path->addNode(new ExpressionIdentifierNode(name("attr")));
			path->addNode(new ExpressionArrayIndexNode(new std::vector<ExpressionNode *>{new ExpressionIntegerNode(code[1] - '0')}));
			path->visit(this);
			return;
		}
		ExpressionStringConstNode text(name(*node->val));
		text.visit(this);
		return;
	}

	if (node->checkForReservedIdents && !node->isAssignment)
	{
		std::string low = *node->val;
		for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (low == "playerattached")
		{
			static std::string sPlayer = "player", sAttachId = "attachid", sThis = "this", sId = "id";
			auto *left = new ExpressionPostfixNode(new ExpressionIdentifierNode(&sPlayer));
			left->addNode(new ExpressionIdentifierNode(&sAttachId));
			auto *right = new ExpressionPostfixNode(new ExpressionIdentifierNode(&sThis));
			right->addNode(new ExpressionIdentifierNode(&sId));
			ExpressionBinaryOpNode equal(left, right, ExpressionOp::Equal);
			equal.visit(this);
			return;
		}
	}

	if (node->checkForReservedIdents)
	{
		std::string low = *node->val;
		for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		static std::string sPlayer = "player", sX = "x", sY = "y", sDir = "dir";
		std::string *member = low == "playerx" ? &sX : low == "playery" ? &sY : low == "playerdir" ? &sDir : nullptr;
		if (member)
		{
			auto *path = new ExpressionPostfixNode(new ExpressionIdentifierNode(&sPlayer));
			path->addNode(new ExpressionIdentifierNode(member));
			path->isAssignment = node->isAssignment;
			path->visit(this);
			return;
		}
	}

	if (node->checkForReservedIdents && !node->isAssignment)
	{
		std::string low = *node->val;
		for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (low == "playerscount")
		{
			static std::string sPlayers = "players", sSize = "size";
			auto *call = new ExpressionFnCallNode(new ExpressionIdentifierNode(&sSize), new ExpressionIdentifierNode(&sPlayers), new std::vector<ExpressionNode *>{});
			call->visit(this);
			return;
		}
	}

	if (!_gs1Event.empty() && node->checkForReservedIdents && !node->isAssignment)
	{
		std::string low = *node->val;
		for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (gs1EventFlagMap().contains(low) || parserContext.isGs1ActionFlag(low))
		{
			byteCode.emit(opcode::OP_TYPE_NUMBER);
			byteCode.emitDynamicNumber(low == _gs1Event ? 1 : 0);
			return;
		}
	}

	static std::unordered_map<std::string, opcode::Opcode> identMappings = {
		{"this", opcode::OP_THIS},
		{"thiso", opcode::OP_THISO},
		{"player", opcode::OP_PLAYER},
		{"playero", opcode::OP_PLAYERO},
		{"level", opcode::OP_LEVEL},
		{"temp", opcode::OP_TEMP},
		{"true", opcode::OP_TYPE_TRUE},
		{"false", opcode::OP_TYPE_FALSE},
		{"null", opcode::OP_TYPE_NULL},
		{"pi", opcode::OP_PI}
	};

	// This is only true for the leading identifier
	// this.testobj.field, it would be true for the first node (this) but false for
	// the second node (testobj) and third node (field) that way reserved keywords
	// can technically be used in field names. don't recommend, but it should work
	if (node->checkForReservedIdents)
	{
		auto identIter = identMappings.find(*node->val);
		if (identIter != identMappings.end())
		{
			byteCode.emit(identIter->second);
			return;
		}
	}

	if (node->checkForReservedIdents)
	{
		auto constant = parserContext.getConstant(*node->val);
		if (constant)
		{
			constant->visit(this);
			return;
		}
	}

	auto id = byteCode.getStringConst(*node->val);

	byteCode.emit(opcode::OP_TYPE_VAR);
	byteCode.emitDynamicNumberUnsigned(id);
}

void GS2CompilerVisitor::Visit(ExpressionIntegerNode *node)
{
	byteCode.emit(opcode::OP_TYPE_NUMBER);
	byteCode.emitDynamicNumber(node->val);
}

void GS2CompilerVisitor::Visit(ExpressionNumberNode *node)
{
	byteCode.emit(opcode::OP_TYPE_NUMBER);
	byteCode.emitDoubleNumber(*node->val);
}

void GS2CompilerVisitor::Visit(ExpressionPostfixNode* node)
{
	assert(!node->nodes.empty());

	// mark our last node as an assignment
	if (node->isAssignment)
		node->nodes.back()->isAssignment = true;

	auto count = node->nodes.size();
	for (auto i = 0; i < count; i++)
	{
		node->nodes[i]->visit(this);

		auto exprType = node->nodes[i]->expressionType();
		if (!(exprType == ExpressionType::EXPR_ARRAY || exprType == ExpressionType::EXPR_MULTIARRAY))
		{
			if (i == 0)
			{
				if (count > 1 && !IsObjectReturningOp(byteCode.getLastOp()))
					/* && byteCode.getLastOp() == opcode::OP_TYPE_VAR*/
				{
					byteCode.emit(opcode::OP_CONV_TO_OBJECT);
				}
			}
			else if (i > 0)
			{
				byteCode.emit(opcode::OP_MEMBER_ACCESS);
				if (i < count - 1)
				{
					byteCode.emit(opcode::OP_CONV_TO_OBJECT);
				}
			}
		}
	}
}

void GS2CompilerVisitor::Visit(ExpressionStringConstNode *node)
{
#ifdef DBGEMITTERS
	printf("String: %s\n", node->val->c_str());
#endif

	auto id = byteCode.getStringConst(*node->val);

	byteCode.emit(opcode::OP_TYPE_STRING);
	byteCode.emitDynamicNumberUnsigned(id);
}

ExpressionType getSigType(char idx) {
	// x -> NONE
	// f -> OP_CONV_TO_FLOAT
	// o -> OP_CONV_TO_OBJECT
	// s -> OP_CONV_TO_STRING

	switch (idx) {
		case 'f': return ExpressionType::EXPR_NUMBER;
		case 'o': return ExpressionType::EXPR_OBJECT;
		case 's': return ExpressionType::EXPR_STRING;
		default: return ExpressionType::EXPR_ANY;
	}
}

static bool isStatementPosition(Node *child, Node *parent)
{
	if (!parent) return false;
	const auto type = parent->NodeType();
	if (type == StatementBlock::NodeName) return true;
	if (type == StatementIfNode::NodeName)
	{
		auto n = static_cast<StatementIfNode *>(parent);
		return child == static_cast<Node *>(n->thenBlock) || child == static_cast<Node *>(n->elseBlock);
	}
	if (type == StatementWhileNode::NodeName) return child == static_cast<Node *>(static_cast<StatementWhileNode *>(parent)->block);
	if (type == StatementWithNode::NodeName) return child == static_cast<Node *>(static_cast<StatementWithNode *>(parent)->block);
	if (type == StatementForEachNode::NodeName) return child == static_cast<Node *>(static_cast<StatementForEachNode *>(parent)->block);
	if (type == StatementForNode::NodeName)
	{
		auto n = static_cast<StatementForNode *>(parent);
		return child == static_cast<Node *>(n->block) || child == static_cast<Node *>(n->postop);
	}
	return false;
}

static bool callValueUnused(ExpressionFnCallNode *node)
{
	Node *child = node;
	Node *parent = node->parent;
	if (parent && parent->NodeType() == ExpressionPostfixNode::NodeName)
	{
		child = parent;
		parent = parent->parent;
	}
	return isStatementPosition(child, parent);
}

static bool containsCall(ExpressionNode *e)
{
	if (e == nullptr) return false;
	const auto t = e->NodeType();
	if (t == ExpressionFnCallNode::NodeName || t == ExpressionNewObjectNode::NodeName) return true;
	if (t == ExpressionBinaryOpNode::NodeName || t == ExpressionStrConcatNode::NodeName)
	{
		auto b = static_cast<ExpressionBinaryOpNode *>(e);
		return containsCall(b->left) || containsCall(b->right);
	}
	if (t == ExpressionUnaryOpNode::NodeName) return containsCall(static_cast<ExpressionUnaryOpNode *>(e)->expr);
	if (t == ExpressionCastNode::NodeName) return containsCall(static_cast<ExpressionCastNode *>(e)->expr);
	if (t == ExpressionInOpNode::NodeName)
	{
		auto n = static_cast<ExpressionInOpNode *>(e);
		return containsCall(n->expr) || containsCall(n->lower) || containsCall(n->higher);
	}
	if (t == ExpressionTernaryOpNode::NodeName)
	{
		auto n = static_cast<ExpressionTernaryOpNode *>(e);
		return containsCall(n->condition) || containsCall(n->leftExpr) || containsCall(n->rightExpr);
	}
	auto any = [](const std::vector<ExpressionNode *>& v) { return std::any_of(v.begin(), v.end(), [](ExpressionNode* x) { return containsCall(x); }); };
	if (t == ExpressionPostfixNode::NodeName) return any(static_cast<ExpressionPostfixNode *>(e)->nodes);
	if (t == ExpressionArrayIndexNode::NodeName) return any(static_cast<ExpressionArrayIndexNode *>(e)->exprList);
	if (t == ExpressionListNode::NodeName) return any(static_cast<ExpressionListNode *>(e)->args);
	if (t == ExpressionNewArrayNode::NodeName) return any(static_cast<ExpressionNewArrayNode *>(e)->dimensions);
	return false;
}

void GS2CompilerVisitor::Visit(ExpressionFnCallNode *node)
{
	auto isObjectCall = (node->objExpr != nullptr);

	if (!_fnDefaults.empty() && node->funcExpr != nullptr)
	{
		bool own = !isObjectCall;
		if (isObjectCall)
		{
			const auto obj = lowerName(node->objExpr->toString());
			own = obj == "this" || obj == "thiso";
		}
		if (own)
			if (auto it = _fnDefaults.find(lowerName(node->funcExpr->toString())); it != _fnDefaults.end())
			{
				const auto& params = it->second->args;
				for (size_t i = node->args.size(); i < params.size() && isDefaultParam(params[i]); ++i)
					node->args.push_back(static_cast<ExpressionBinaryOpNode *>(params[i])->right);
			}
	}

	if (!isObjectCall && node->args.size() == 1 && node->funcExpr != nullptr && node->funcExpr->NodeType() == ExpressionIdentifierNode::NodeName
		&& (*static_cast<ExpressionIdentifierNode *>(node->funcExpr)->val == "#s" || *static_cast<ExpressionIdentifierNode *>(node->funcExpr)->val == "#v"))
	{
		node->args[0]->visit(this);
		return;
	}

	if (!isObjectCall && node->args.size() == 1 && node->funcExpr != nullptr && node->funcExpr->NodeType() == ExpressionIdentifierNode::NodeName
		&& lowerName(*static_cast<ExpressionIdentifierNode *>(node->funcExpr)->val) == "strtofloat")
	{
		auto *cast = new ExpressionCastNode(node->args[0], ExpressionCastNode::CastType::FLOAT);
		cast->visit(this);
		return;
	}

	if (!isObjectCall && node->funcExpr != nullptr && node->funcExpr->NodeType() == ExpressionIdentifierNode::NodeName)
	{
		const std::string& code = *static_cast<ExpressionIdentifierNode *>(node->funcExpr)->val;
		if (code == "#e" && node->args.size() == 3)
		{
			static std::string sSubstring = "substring";
			auto *call = new ExpressionFnCallNode(new ExpressionIdentifierNode(&sSubstring), node->args[2], new std::vector<ExpressionNode *>{node->args[0], node->args[1]});
			call->visit(this);
			return;
		}
		if (code == "#I" && node->args.size() == 2)
		{
			ExpressionPostfixNode *path;
			if (node->args[0]->NodeType() == ExpressionPostfixNode::NodeName)
			{
				auto *src = static_cast<ExpressionPostfixNode *>(node->args[0]);
				path = new ExpressionPostfixNode(src->nodes[0]);
				for (size_t k = 1; k < src->nodes.size(); ++k) path->addNode(src->nodes[k]);
			}
			else
				path = new ExpressionPostfixNode(node->args[0]);
			path->addNode(new ExpressionArrayIndexNode(new std::vector<ExpressionNode *>{node->args[1]}));
			path->visit(this);
			return;
		}
	}

	if (!isObjectCall && node->args.size() == 1 && node->funcExpr != nullptr && node->funcExpr->NodeType() == ExpressionIdentifierNode::NodeName
		&& *static_cast<ExpressionIdentifierNode *>(node->funcExpr)->val == "#t")
	{
		static std::string sTokens = "tokens";
		auto *path = new ExpressionPostfixNode(new ExpressionIdentifierNode(&sTokens));
		path->addNode(new ExpressionArrayIndexNode(new std::vector<ExpressionNode *>{node->args[0]}));
		path->visit(this);
		return;
	}

	if (!isObjectCall && node->funcExpr != nullptr && node->funcExpr->NodeType() == ExpressionIdentifierNode::NodeName
		&& !node->args.empty() && node->args.size() <= 2)
	{
		const std::string& code = *static_cast<ExpressionIdentifierNode *>(node->funcExpr)->val;
		if (code.size() >= 2 && code[0] == '#')
		{
			static std::unordered_map<std::string, std::unique_ptr<std::string>> names;
			auto nm = [&](const std::string& n) -> std::string * { auto& slot = names[n]; if (!slot) slot = std::make_unique<std::string>(n); return slot.get(); };
			auto id = [&](const std::string& n) { return new ExpressionIdentifierNode(nm(n)); };
			auto index = [](ExpressionNode *e) { return new ExpressionArrayIndexNode(new std::vector<ExpressionNode *>{e}); };
			auto element = [&](const char *list, ExpressionNode *i) { auto *p = new ExpressionPostfixNode(id(list)); p->addNode(index(i)); return p; };
			static const std::unordered_map<std::string, std::string> members = {
				{"a", "account"}, {"m", "ani"}, {"c", "chat"}, {"g", "guild"}, {"n", "nick"},
				{"1", "swordimg"}, {"2", "shieldimg"}, {"3", "headimg"}, {"5", "horseimg"}, {"8", "bodyimg"}};
			const std::string c = code.substr(1);
			ExpressionNode *a0 = node->args[0];
			ExpressionNode *out = nullptr;
			if (node->args.size() == 1)
			{
				if (const auto it = members.find(c); it != members.end()) { auto *p = element("players", a0); p->addNode(id(it->second)); out = p; }
				else if (c.size() == 2 && (c[0] == 'C' || c[0] == 'P') && c[1] >= (c[0] == 'C' ? '0' : '1') && c[1] <= (c[0] == 'C' ? '5' : '9'))
				{
					auto *p = element("players", a0);
					p->addNode(id(c[0] == 'C' ? "colors" : "attr"));
					p->addNode(index(new ExpressionIntegerNode(c[1] - '0')));
					out = p;
				}
				else if (c == "P") { auto *p = new ExpressionPostfixNode(id("player")); p->addNode(id("attr")); p->addNode(index(a0)); out = p; }
				else if (c == "p") out = element("params", a0);
				else if (c == "f" || c == "W" || c == "w")
				{
					auto *p = element(c == "f" ? "npcs" : "weapons", a0);
					p->addNode(id(c == "w" ? "name" : "image"));
					out = p;
				}
				else if (c == "K" || c == "k") out = new ExpressionFnCallNode(id(c == "K" ? "char" : "keyname"), nullptr, new std::vector<ExpressionNode *>{a0});
				else if (c == "R" || c == "T") out = new ExpressionFnCallNode(id(c == "R" ? "random" : "trim"), a0, new std::vector<ExpressionNode *>());
			}
			else if (c == "P")
			{
				auto *p = element("players", node->args[1]);
				p->addNode(id("attr"));
				p->addNode(index(a0));
				out = p;
			}
			if (out != nullptr)
			{
				out->visit(this);
				return;
			}
		}
	}

	if (!isObjectCall && node->args.size() == 1 && node->funcExpr != nullptr && node->funcExpr->NodeType() == ExpressionIdentifierNode::NodeName
		&& lowerName(*static_cast<ExpressionIdentifierNode *>(node->funcExpr)->val) == "keycode")
	{
		static std::string sGetKeyCode = "getkeycode";
		static std::list<std::string> sChars;
		ExpressionNode *a = node->args[0];
		if (a->NodeType() == ExpressionPostfixNode::NodeName && static_cast<ExpressionPostfixNode *>(a)->nodes.size() == 1)
			a = static_cast<ExpressionPostfixNode *>(a)->nodes[0];
		std::string ch;
		if (a->NodeType() == ExpressionIdentifierNode::NodeName && static_cast<ExpressionIdentifierNode *>(a)->val->size() == 1)
			ch = *static_cast<ExpressionIdentifierNode *>(a)->val;
		else if (a->NodeType() == ExpressionIntegerNode::NodeName && static_cast<ExpressionIntegerNode *>(a)->val >= 0 && static_cast<ExpressionIntegerNode *>(a)->val <= 9)
			ch = std::to_string(static_cast<ExpressionIntegerNode *>(a)->val);
		if (!ch.empty())
		{
			auto *text = new ExpressionStringConstNode(&sChars.emplace_back(ch));
			text->parent = node;
			node->args[0] = text;
		}
		auto *fn = new ExpressionIdentifierNode(&sGetKeyCode);
		fn->parent = node;
		node->funcExpr = fn;
	}

	if (!isObjectCall && node->args.empty() && node->funcExpr != nullptr && node->funcExpr->NodeType() == ExpressionIdentifierNode::NodeName
		&& lowerName(*static_cast<ExpressionIdentifierNode *>(node->funcExpr)->val) == "stopsound")
	{
		static std::string sNoFile;
		auto *empty = new ExpressionStringConstNode(&sNoFile);
		empty->parent = node;
		node->args.push_back(empty);
	}

	if (!isObjectCall && node->args.size() == 1)
	{
		std::string fn = node->funcExpr->toString();
		for (auto& ch : fn) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (fn == "setani" || fn == "setcharani" || fn == "playersetani")
		{
			static std::string sEmpty;
			auto *empty = new ExpressionStringConstNode(&sEmpty);
			empty->parent = node;
			node->args.push_back(empty);
		}
	}

	if (!isObjectCall && !_gs1Event.empty())
	{
		std::string fn = node->funcExpr->toString();
		for (auto& ch : fn) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (fn == "strequals" || fn == "strcontains" || fn == "startswith")
		{
			for (auto& arg : node->args)
			{
				ExpressionNode *a = arg;
				if (a && a->NodeType() == ExpressionPostfixNode::NodeName && static_cast<ExpressionPostfixNode *>(a)->nodes.size() == 1)
					a = static_cast<ExpressionPostfixNode *>(a)->nodes.front();
				if (!a || a->NodeType() != ExpressionIdentifierNode::NodeName) continue;
				const std::string& w = *static_cast<ExpressionIdentifierNode *>(a)->val;
				if (w.empty() || w[0] == '#' || w == "this" || w == "thiso" || w == "player" || w == "temp" || w == "params") continue;
				auto *text = new ExpressionStringConstNode(static_cast<ExpressionIdentifierNode *>(a)->val);
				text->parent = node;
				arg = text;
			}
		}
	}

	if (!isObjectCall && node->args.size() == 2 && node->funcExpr != nullptr && node->funcExpr->NodeType() == ExpressionIdentifierNode::NodeName
		&& lowerName(*static_cast<ExpressionIdentifierNode *>(node->funcExpr)->val) == "startswith")
	{
		static std::string sStarts = "starts";
		auto *call = new ExpressionFnCallNode(new ExpressionIdentifierNode(&sStarts), node->args[1], new std::vector<ExpressionNode *>{node->args[0]});
		call->visit(this);
		return;
	}

	if (!isObjectCall && node->args.size() == 2 && node->funcExpr != nullptr && node->funcExpr->NodeType() == ExpressionIdentifierNode::NodeName
		&& lowerName(*static_cast<ExpressionIdentifierNode *>(node->funcExpr)->val) == "strcontains")
	{
		static std::string sPos = "pos", sLower = "lowercase";
		auto *lowStr = new ExpressionFnCallNode(new ExpressionIdentifierNode(&sLower), nullptr, new std::vector<ExpressionNode *>{node->args[0]});
		auto *lowPart = new ExpressionFnCallNode(new ExpressionIdentifierNode(&sLower), nullptr, new std::vector<ExpressionNode *>{node->args[1]});
		auto *call = new ExpressionFnCallNode(new ExpressionIdentifierNode(&sPos), lowStr, new std::vector<ExpressionNode *>{lowPart});
		ExpressionBinaryOpNode atLeast(call, new ExpressionIntegerNode(0), ExpressionOp::GreaterThanOrEqual);
		atLeast.visit(this);
		return;
	}

	if (!isObjectCall && !node->args.empty() && node->args.front()->NodeType() == ExpressionStringConstNode::NodeName)
	{
		static const std::unordered_map<std::string, std::string> gs1ListFns = {
			{"addstring", "add"}, {"deletestring", "delete"}, {"insertstring", "insert"}, {"replacestring", "replace"}, {"removestring", "remove"}};
		const auto fn = gs1ListFns.find(node->funcExpr->toString());
		const std::string path = *static_cast<ExpressionStringConstNode *>(node->args.front())->val;
		std::vector<std::string> parts;
		bool valid = fn != gs1ListFns.end() && !path.empty();
		for (size_t start = 0; valid && start <= path.size();)
		{
			const auto dot = std::min(path.find('.', start), path.size());
			std::string part = path.substr(start, dot - start);
			valid = !part.empty() && !std::isdigit(static_cast<unsigned char>(part[0]))
				&& std::all_of(part.begin(), part.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
			parts.push_back(std::move(part));
			start = dot + 1;
		}
		if (valid)
		{
			std::vector<std::unique_ptr<std::string>> names;
			std::vector<std::unique_ptr<Node>> made;
			auto ident = [&](const std::string& text) {
				names.push_back(std::make_unique<std::string>(text));
				auto id = new ExpressionIdentifierNode(names.back().get());
				made.emplace_back(id);
				return id;
			};
			auto postfix = new ExpressionPostfixNode(ident(parts.front()));
			made.emplace_back(postfix);
			for (size_t k = 1; k < parts.size(); ++k)
				postfix->addNode(ident(parts[k]));
			auto rest = new std::vector<ExpressionNode *>(node->args.begin() + 1, node->args.end());
			auto call = new ExpressionFnCallNode(ident(fn->second), postfix, rest);
			made.emplace_back(call);
			call->parent = node->parent;
			call->visit(this);
			for (auto argNode : node->args)
				argNode->parent = node;
			return;
		}
	}

	if (isObjectCall && node->args.empty())
	{
		const std::string name = node->funcExpr->toString();
		if (name == "lower" || name == "upper")
		{
			byteCode.emit(opcode::OP_TYPE_ARRAY);
			node->objExpr->visit(this);
			byteCode.emitConversionOp(node->objExpr->expressionType(), ExpressionType::EXPR_STRING);
			auto id = byteCode.getStringConst(name == "lower" ? "lowercase" : "uppercase");
			byteCode.emit(opcode::OP_TYPE_VAR);
			byteCode.emitDynamicNumberUnsigned(id);
			byteCode.emit(opcode::OP_CALL);
			if (callValueUnused(node))
				byteCode.emit(opcode::OP_INDEX_DEC);
			return;
		}
	}

	// Build-in commands
	auto& cmdList = (isObjectCall ? builtIn.builtInObjMap : builtIn.builtInCmdMap);
	std::string funcName = node->funcExpr->toString();

	if (isObjectCall)
	{
		auto it = builtIn.builtInObjMap.find(funcName);
		const bool objectFirst = it != builtIn.builtInObjMap.end()
			&& (it->second.flags & CmdFlags::CMD_OBJECT_FIRST) == CmdFlags::CMD_OBJECT_FIRST
			&& it->second.convert_object_op == opcode::Opcode::OP_CONV_TO_OBJECT;
		if (objectFirst && !containsCall(node->objExpr)
			&& std::any_of(node->args.begin(), node->args.end(), [](ExpressionNode* a) { return containsCall(a); }))
		{
			++_safeArgDepth;
			std::vector<std::unique_ptr<std::string>> names;
			std::vector<std::unique_ptr<Node>> made;
			auto ident = [&](const std::string& text) {
				names.push_back(std::make_unique<std::string>(text));
				auto id = new ExpressionIdentifierNode(names.back().get());
				made.emplace_back(id);
				return id;
			};
			auto tempVar = [&](size_t i) {
				auto p = new ExpressionPostfixNode(ident("temp"));
				made.emplace_back(p);
				p->addNode(ident("__gs2arg" + std::to_string(_safeArgDepth) + "_" + std::to_string(i)));
				return p;
			};
			const bool reversed = (it->second.flags & CmdFlags::CMD_REVERSE_ARGS) == CmdFlags::CMD_REVERSE_ARGS;
			const size_t n = node->args.size();
			for (size_t k = 0; k < n; ++k)
			{
				const size_t i = reversed ? n - 1 - k : k;
				auto assign = new ExpressionBinaryOpNode(tempVar(i), node->args[i], ExpressionOp::Assign, true);
				made.emplace_back(assign);
				assign->parent = nullptr;
				assign->visit(this);
			}
			auto rest = new std::vector<ExpressionNode *>();
			for (size_t i = 0; i < n; ++i)
				rest->push_back(tempVar(i));
			auto call = new ExpressionFnCallNode(node->funcExpr, node->objExpr, rest);
			made.emplace_back(call);
			call->parent = node->parent;
			call->visit(this);
			node->funcExpr->parent = node;
			node->objExpr->parent = node;
			for (auto argNode : node->args)
				argNode->parent = node;
			--_safeArgDepth;
			return;
		}
	}

#ifdef DBGEMITTERS
	printf("Call Function: %s (obj call: %d)\n", funcName.c_str(), isObjectCall ? 1 : 0);
#endif

	auto iter = cmdList.find(funcName);
	BuiltInCmd cmd = (iter != cmdList.end() ? iter->second : (isObjectCall ? defaultObjCall : defaultCall));

	{
		auto argumentVisitFn = [&](auto arg_iter, auto arg_iter_end, auto sig_iter, auto sig_iter_end) {
			const auto& sig = cmd.sig;

			// we need to skip over the return value
			if (sig_iter != sig_iter_end)
				++sig_iter;

			for (; arg_iter != arg_iter_end; ++arg_iter)
			{
				char sig_ch = 'x';
				if (sig_iter != sig_iter_end)
				{
					sig_ch = *sig_iter;
					++sig_iter;
				}

				ExpressionNode* node = *arg_iter;
				node->visit(this);
				byteCode.emitConversionOp(node->expressionType(), getSigType(sig_ch));
			}
		};

		auto objectVisitFn = [&]() {
			if (isObjectCall)
				node->objExpr->visit(this);

			// Convert the object to a specific type
			// Explanation: Some functions (like string functions, ex: str.substr(start, end)) are really passed as
			// substr(str, start, end) and so we need to ensure the first argument is in fact a string so we convert that here.
			if (cmd.convert_object_op != opcode::Opcode::OP_NONE && byteCode.getLastOp() != cmd.convert_object_op)
			{
				if (cmd.convert_object_op == opcode::Opcode::OP_CONV_TO_OBJECT)
				{
					if (!IsObjectReturningOp(byteCode.getLastOp()))
					{
						byteCode.emit(cmd.convert_object_op);
					}
				}
				else byteCode.emit(cmd.convert_object_op);
			}
		};

		if ((cmd.flags & CmdFlags::CMD_OBJECT_FIRST) == CmdFlags::CMD_OBJECT_FIRST)
		{
			objectVisitFn();
		}

		if ((cmd.flags & CmdFlags::CMD_USE_ARRAY) == CmdFlags::CMD_USE_ARRAY)
		{
			byteCode.emit(opcode::OP_TYPE_ARRAY);
		}

		if ((cmd.flags & CmdFlags::CMD_REVERSE_ARGS) == CmdFlags::CMD_REVERSE_ARGS)
		{
			// note: reversing both args and signature
			argumentVisitFn(node->args.rbegin(), node->args.rend(), cmd.sig.rbegin(), cmd.sig.rend());
		}
		else
		{
			// obj.tokenize has a default parameter of " ,"
			if (node->args.empty() && cmd.op == opcode::Opcode::OP_OBJ_TOKENIZE)
			{
				auto id = byteCode.getStringConst(" ,");
				byteCode.emit(opcode::OP_TYPE_STRING);
				byteCode.emitDynamicNumberUnsigned(id);
			}
			else
			{
				argumentVisitFn(node->args.begin(), node->args.end(), cmd.sig.begin(), cmd.sig.end());
				if (cmd.op == opcode::Opcode::OP_OBJ_SUBSTR && node->args.size() == 1)
				{
					byteCode.emit(opcode::OP_TYPE_NUMBER);
					byteCode.emitDynamicNumber(32767);
				}
			}
		}

		if ((cmd.flags & CmdFlags::CMD_OBJECT_FIRST) != CmdFlags::CMD_OBJECT_FIRST)
		{
			objectVisitFn();
		}

		if (cmd.op == opcode::OP_CALL)
		{
			node->funcExpr->visit(this);

			if (isObjectCall)
				byteCode.emit(opcode::OP_MEMBER_ACCESS);
		}

		byteCode.emit(cmd.op);
	}

	// Handling of discarding unused return values
	//
	// We need to pop the return value off the stack if the value is not going
	// to be used in the next op. All function calls are wrapped in an ExpressionPostfixNode,
	// and if the parent node of the postfix node is a statement block then we can assume
	// the return value is unused and emit OP_INDEX_DEC to pop the value off the stack.
	if ((cmd.flags & CmdFlags::CMD_RETURN_VALUE) == CmdFlags::CMD_RETURN_VALUE)
	{
		assert(node->parent);
		if (callValueUnused(node))
		{
			byteCode.emit(opcode::OP_INDEX_DEC);
		}
	}

	// Any scripts that are joined by this npc/weapon need to be compiled and sent before
	// the client can execute this script, so we are keeping track of any calls to join
	// with string constants so we can precompile these scripts and send them ahead of time
	if (funcName == "join")
	{
		if (node->args.size() == 1)
		{
			if (node->args[0]->expressionType() == ExpressionType::EXPR_STRING)
			{
				joinedClasses.insert(node->args[0]->toString());
			}
		}
	}
}

void GS2CompilerVisitor::Visit(ExpressionFnObject *node)
{
	// We are emitting the jump before the function-decl node
	byteCode.emit(opcode::OP_SET_INDEX);
	byteCode.emit(char(0xF4));
	byteCode.emit(short(0));
	auto jmpLoc = byteCode.getBytecodePos();

	// Visit the function declaration node
	Visit(&node->fnNode);

	// Emit jump for the above index, skipping over the lambda function
	byteCode.emit(short(byteCode.getOpIndex()), jmpLoc - 2);

	// this
	byteCode.emit(opcode::OP_THIS);

	// assigned anonymous function name
	auto id = byteCode.getStringConst(*node->ident);
	byteCode.emit(opcode::OP_TYPE_VAR);
	byteCode.emitDynamicNumberUnsigned(id);

	// access this.function_name as an object
	byteCode.emit(opcode::OP_MEMBER_ACCESS);
	byteCode.emit(opcode::OP_CONV_TO_OBJECT);
}

void GS2CompilerVisitor::Visit(StatementReturnNode *node)
{
	if (node->expr)
	{
		label_id save_labels[] = { success_label, fail_label };

		fail_label = success_label = createLabel();

		node->expr->visit(this);

		setLocation(success_label, byteCode.getOpIndex());
		success_label = save_labels[0];
		fail_label = save_labels[1];
	}
	else
	{
		byteCode.emit(opcode::OP_TYPE_NUMBER);
		byteCode.emitDynamicNumber(0);
	}

	byteCode.emit(opcode::OP_RET);
}

void GS2CompilerVisitor::Visit(StatementIfNode* node)
{
	label_id save_labels[] = { success_label, fail_label };

	auto new_success_label = createLabel();
	auto new_fail_label = createLabel();

	{
		success_label = new_success_label;
		fail_label = new_fail_label;

		{
			_isInlineConditional = false;
			node->expr->visit(this);
			_isInlineConditional = true;
		}

		// Convert the result of the expression to a number since this
		// value will be used for the following if () stmt
		if (!IsBooleanReturningOp(byteCode.getLastOp()))
			byteCode.emitConversionOp(node->expr->expressionType(), ExpressionType::EXPR_NUMBER);

		// set the break point to the start of the OP_IF instruction
		setLocation(new_success_label, byteCode.getOpIndex());

		byteCode.emit(opcode::OP_IF);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));
		addLocation(new_fail_label, byteCode.getBytecodePos() - 2);

		node->thenBlock->visit(this);

		// OP_IF jumps to this location if the condition is false, so we
		// continue to the next instruction, but if their is an else-block we must
		// skip the next instruction since its a jmp to the end of the if-else chain
		auto nextOpcode = byteCode.getOpIndex() + (node->elseBlock ? 1 : 0);
		setLocation(new_fail_label, nextOpcode);
	}

	success_label = save_labels[0];
	fail_label = save_labels[1];

	if (node->elseBlock)
	{
		// emit a jump to the end of this else block for the previous if-block
		byteCode.emit(opcode::OP_SET_INDEX);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));

		auto elseLoc = byteCode.getBytecodePos() - 2;

		node->elseBlock->visit(this);
		byteCode.emit(short(byteCode.getOpIndex()), elseLoc);

		success_label = save_labels[0];
		fail_label = save_labels[1];
	}
}

void GS2CompilerVisitor::Visit(ExpressionNewArrayNode *node)
{
	assert(!node->dimensions.empty());

	node->dimensions[0]->visit(this);
	byteCode.emitConversionOp(node->dimensions[0]->expressionType(), ExpressionType::EXPR_NUMBER);
	byteCode.emit(opcode::OP_ARRAY_NEW);

	for (size_t i = 1; i < node->dimensions.size(); i++)
	{
		node->dimensions[i]->visit(this);
		byteCode.emitConversionOp(node->dimensions[i]->expressionType(), ExpressionType::EXPR_NUMBER);
		byteCode.emit(opcode::OP_ARRAY_NEW_MULTIDIM);
	}
}

void GS2CompilerVisitor::Visit(ExpressionNewObjectNode *node)
{
	// TODO(joey): more testing needed
	// temp.a = new TStaticVar("str") will return a regular string,
	// but if there is additional args it has no effect on the output.

	const bool dynamicType = node->newExpr->NodeType() != ExpressionIdentifierNode::NodeName;
	uint32_t identIdx = 0;
	if (!dynamicType)
		identIdx = byteCode.getStringConst(*reinterpret_cast<ExpressionIdentifierNode*>(node->newExpr)->val);

	// new only works with one argument, and the argument is the object name
	if (node->args.size() == 1)
	{
		node->args.front()->visit(this);
		byteCode.emit(opcode::OP_INLINE_NEW);
	}
	else
	{
		byteCode.emit(opcode::OP_TYPE_VAR);
		byteCode.emitDynamicNumberUnsigned(byteCode.getStringConst("unknown_object"));
	}

	if (dynamicType)
	{
		node->newExpr->visit(this);
		byteCode.emitConversionOp(node->newExpr->expressionType(), ExpressionType::EXPR_STRING);
	}
	else
	{
		byteCode.emit(opcode::OP_TYPE_STRING);
		byteCode.emitDynamicNumberUnsigned(identIdx);
	}

	byteCode.emit(opcode::OP_NEW_OBJECT);
}

void GS2CompilerVisitor::Visit(StatementWhileNode *node)
{
	label_id save_labels[] = {success_label, fail_label, continue_label, break_label};

	if (node->doWhile)
	{
		auto new_break_label = createLabel();
		auto new_continue_label = createLabel();
		auto start_label = createLabel();
		break_label = new_break_label;
		continue_label = new_continue_label;
		enterNamed(node, new_break_label, new_continue_label);

		setLocation(start_label, byteCode.getOpIndex());
		byteCode.emit(opcode::OP_CMD_CALL);
		node->block->visit(this);

		setLocation(new_continue_label, byteCode.getOpIndex());
		{
			node->expr->visit(this);
		}
		byteCode.emitConversionOp(node->expr->expressionType(), ExpressionType::EXPR_NUMBER);
		byteCode.emit(opcode::OP_IF);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));
		addLocation(new_break_label, byteCode.getBytecodePos() - 2);

		byteCode.emit(opcode::OP_SET_INDEX);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));
		addLocation(start_label, byteCode.getBytecodePos() - 2);

		setLocation(new_break_label, byteCode.getOpIndex());
		leaveNamed(node);
	}
	else
	{
		auto new_break_label = createLabel();
		auto new_continue_label = createLabel();

		break_label = new_break_label;
		continue_label = new_continue_label;
		enterNamed(node, new_break_label, new_continue_label);

		// Set the continue breakpoint to the start of the loop
		setLocation(continue_label, byteCode.getOpIndex());

		{
			node->expr->visit(this);
		}

		byteCode.emitConversionOp(node->expr->expressionType(), ExpressionType::EXPR_NUMBER);

		byteCode.emit(opcode::OP_IF);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));
		addLocation(new_break_label, byteCode.getBytecodePos() - 2);

		// Increment loop count
		byteCode.emit(opcode::OP_CMD_CALL);

		node->block->visit(this);

		// Jump back to condition
		byteCode.emit(opcode::OP_SET_INDEX);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));
		addLocation(new_continue_label, byteCode.getBytecodePos() - 2);

		// Set the fail breakpoint to after the while-statement
		setLocation(new_break_label, byteCode.getOpIndex());
		leaveNamed(node);
	}

	// restore labels
	success_label = save_labels[0];
	fail_label = save_labels[1];
	continue_label = save_labels[2];
	break_label = save_labels[3];
}

void GS2CompilerVisitor::Visit(StatementBreakNode* node)
{
	if (!node->target.empty())
	{
		if (const auto *nl = findNamed(node->target); nl != nullptr)
		{
			for (int k = 0; k < 3 * (_foreachLevel - nl->foreachLevel); ++k) byteCode.emit(opcode::OP_INDEX_DEC);
			byteCode.emit(opcode::OP_SET_INDEX);
			byteCode.emit(char(0xF4));
			byteCode.emit(short(0));
			addLocation(nl->breakLabel, byteCode.getBytecodePos() - 2);
			return;
		}
		parserContext.addError({ ErrorLevel::E_WARNING, GS2CompilerError::ErrorCategory::Compiler, std::format("`break {}`: no such label", node->target) });
	}
	if (break_label <= 0)
	{
		std::string errorMsg = std::format("`break` outside loop detected");
		parserContext.addError({ ErrorLevel::E_WARNING, GS2CompilerError::ErrorCategory::Compiler, std::move(errorMsg) });
		return;
	}

	// Emit jump out of loop
	byteCode.emit(opcode::OP_SET_INDEX);
	byteCode.emit(char(0xF4));
	byteCode.emit(short(0));
	addLocation(break_label, byteCode.getBytecodePos() - 2);
}

void GS2CompilerVisitor::Visit(StatementContinueNode* node)
{
	if (!node->target.empty())
	{
		if (const auto *nl = findNamed(node->target); nl != nullptr && nl->continueLabel > 0)
		{
			for (int k = 0; k < 3 * (_foreachLevel - nl->foreachLevel); ++k) byteCode.emit(opcode::OP_INDEX_DEC);
			byteCode.emit(opcode::OP_SET_INDEX);
			byteCode.emit(char(0xF4));
			byteCode.emit(short(0));
			addLocation(nl->continueLabel, byteCode.getBytecodePos() - 2);
			return;
		}
		parserContext.addError({ ErrorLevel::E_WARNING, GS2CompilerError::ErrorCategory::Compiler, std::format("`continue {}`: no such label", node->target) });
	}
	if (continue_label <= 0)
	{
		std::string errorMsg = std::format("`continue` outside loop detected");
		parserContext.addError({ ErrorLevel::E_WARNING, GS2CompilerError::ErrorCategory::Compiler, std::move(errorMsg) });
		return;
	}

	// Emit jump back to the loop-condition
	byteCode.emit(opcode::OP_SET_INDEX);
	byteCode.emit(char(0xF4));
	byteCode.emit(short(0));
	addLocation(continue_label, byteCode.getBytecodePos() - 2);
}

void GS2CompilerVisitor::Visit(StatementForNode *node)
{
	// Emit init expression
	if (node->init)
		node->init->visit(this);

	// Start of loop
	auto startLoopOp = byteCode.getOpIndex();

	// Emit the condition expression
	if (node->cond)
	{
		node->cond->visit(this);
		byteCode.emitConversionOp(node->cond->expressionType(), ExpressionType::EXPR_NUMBER);
	}
	else
	{
		// No condition, so while (true)
		// note: parser should throw a syntax error so this should never really occur.
		byteCode.emit(opcode::OP_TYPE_TRUE);
	}

	label_id save_labels[] = {success_label, fail_label, continue_label, break_label};

	{
		auto new_break_label = createLabel();
		auto new_continue_label = createLabel();

		break_label = new_break_label;
		continue_label = new_continue_label;
		enterNamed(node, new_break_label, new_continue_label);

		// Emit if-loop on conditional expression, with a failed jump to the end-block
		byteCode.emit(opcode::OP_IF);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));

		// Add break location for the jump out of the loop
		addLocation(new_break_label, byteCode.getBytecodePos() - 2);

		// Increment loop count
		byteCode.emit(opcode::OP_CMD_CALL);

		// Emit block
		if (node->block)
			node->block->visit(this);

		// Set the continue location before the post-op
		setLocation(new_continue_label, byteCode.getOpIndex());

		// Emit post-op
		if (node->postop)
		{
			// TODO(joey): discard return
			node->postop->visit(this);
		}

		// Emit jump back to condition
		byteCode.emit(opcode::OP_SET_INDEX);
		byteCode.emitDynamicNumber(startLoopOp);

		// Write out the breakpoint jumps
		setLocation(new_break_label, byteCode.getOpIndex());
		leaveNamed(node);
	}

	// restore labels
	success_label = save_labels[0];
	fail_label = save_labels[1];
	continue_label = save_labels[2];
	break_label = save_labels[3];
}

void GS2CompilerVisitor::Visit(StatementNewNode* node)
{
	assert(node->args.size() == 1);

	// emit args
	for (const auto& n : node->args)
		n->visit(this);

	byteCode.emit(opcode::OP_INLINE_NEW);

	byteCode.emit(opcode::OP_COPY_LAST_OP);
	byteCode.emit(opcode::OP_COPY_LAST_OP);
	byteCode.emit(opcode::OP_COPY_LAST_OP);

	// emit object type
	auto id = byteCode.getStringConst(*node->ident);
	byteCode.emit(opcode::OP_TYPE_STRING);
	byteCode.emitDynamicNumberUnsigned(id);

	// official emits this
	byteCode.emit(opcode::OP_CONV_TO_STRING);

	byteCode.emit(opcode::OP_NEW_OBJECT);
	byteCode.emit(opcode::OP_ASSIGN);

	// with statement
	byteCode.emit(opcode::OP_CONV_TO_OBJECT);

	byteCode.emit(opcode::OP_WITH);
	byteCode.emit(char(0xF4));
	byteCode.emit(short(0));

	auto withLoc = byteCode.getBytecodePos() - 2;

	int prevNewObjectCount = _newObjectCount++;
	if (node->stmtBlock)
		node->stmtBlock->visit(this);

	byteCode.emit(opcode::OP_WITHEND);
	byteCode.emit(short(byteCode.getOpIndex()), withLoc);

	///////
	// call addcontrol
	for (int i = 0; i < _newObjectCount - prevNewObjectCount; i++)
	{
		byteCode.emit(opcode::OP_TYPE_ARRAY);
		byteCode.emit(opcode::OP_SWAP_LAST_OPS);

		auto addControlId = byteCode.getStringConst("addcontrol");
		byteCode.emit(opcode::OP_TYPE_VAR);
		byteCode.emitDynamicNumberUnsigned(addControlId);
		byteCode.emit(opcode::OP_CALL);
		byteCode.emit(opcode::OP_INDEX_DEC);
	}

	_newObjectCount--;
}

void GS2CompilerVisitor::Visit(StatementWithNode* node)
{
	node->expr->visit(this);
	byteCode.emit(opcode::OP_CONV_TO_OBJECT);

	byteCode.emit(opcode::OP_WITH);
	byteCode.emit(char(0xF4));
	byteCode.emit(short(0));

	auto withLoc = byteCode.getBytecodePos() - 2;
	if (node->block)
		node->block->visit(this);

	byteCode.emit(opcode::OP_WITHEND);
	byteCode.emit(short(byteCode.getOpIndex()), withLoc);
}

void GS2CompilerVisitor::Visit(ExpressionListNode* node)
{
	byteCode.emit(opcode::OP_TYPE_ARRAY);

	for (auto it = node->args.rbegin(); it != node->args.rend(); ++it)
	{
		assert(*it);
		(*it)->visit(this);
	}

	byteCode.emit(opcode::OP_ARRAY_END);
}

void GS2CompilerVisitor::Visit(StatementForEachNode *node)
{
	// push name / expression
	node->name->visit(this);
	node->expr->visit(this);
	byteCode.emit(opcode::OP_CONV_TO_OBJECT);

	// push index to stack
	byteCode.emit(opcode::OP_TYPE_NUMBER);
	byteCode.emitDynamicNumber(0);

	label_id save_labels[] = { success_label, fail_label, continue_label, break_label };

	{
		auto new_break_label = createLabel();
		auto new_continue_label = createLabel();

		break_label = new_break_label;
		continue_label = new_continue_label;
		++_foreachLevel;
		enterNamed(node, new_break_label, new_continue_label);

		auto startLoopOp = byteCode.getOpIndex();
		byteCode.emit(opcode::OP_FOREACH);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));

		addLocation(new_break_label, byteCode.getBytecodePos() - 2);

		byteCode.emit(opcode::OP_CMD_CALL);
		node->block->visit(this);

		// Set the continue location before we increment the idx
		setLocation(new_continue_label, byteCode.getOpIndex());
		byteCode.emit(opcode::OP_INC);

		// jump to beginning of the for-each loop
		byteCode.emit(opcode::OP_SET_INDEX);
		byteCode.emitDynamicNumber(startLoopOp);

		setLocation(new_break_label, byteCode.getOpIndex());
		byteCode.emit(opcode::OP_INDEX_DEC);
		byteCode.emit(opcode::OP_INDEX_DEC);
		byteCode.emit(opcode::OP_INDEX_DEC);
		leaveNamed(node);
		--_foreachLevel;
	}

	// restore labels
	success_label = save_labels[0];
	fail_label = save_labels[1];
	continue_label = save_labels[2];
	break_label = save_labels[3];
}

void GS2CompilerVisitor::Visit(StatementSwitchNode* node)
{
	// emit jump to case-test
	// case-list:
	// record case-block start
	// emit case-block
	// emit jump to endloc // actually no
	// ...repeat..

	// case-test:
	// push switch-expr
	// copy last operand
	// push case-expr
	// push ==
	// opcode 2 if equal, jmp to corresponding case-block

	// endloc:
	// ....

	// save labels
	label_id save_labels[] = { break_label, continue_label, success_label, fail_label };

	{
		auto new_break_label = createLabel();
		enterNamed(node, new_break_label, 0);

		std::vector<label_id> caseStartOp;

		// jump to case-test
		byteCode.emit(opcode::OP_SET_INDEX);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));
		size_t caseTestLoc = byteCode.getBytecodePos() - 2;

		// case-list:
		for (const auto& caseNode : node->cases)
		{
			auto new_case_label = createLabel();
			setLocation(new_case_label, byteCode.getOpIndex());

			for (const auto& caseExpr : caseNode.exprList)
				caseStartOp.push_back(new_case_label);

			break_label = new_break_label;
			continue_label = new_case_label;
			caseNode.block->visit(this);
		}

		byteCode.emit(opcode::OP_SET_INDEX);
		byteCode.emit(char(0xF4));
		byteCode.emit(short(0));
		addLocation(new_break_label, byteCode.getBytecodePos() - 2);

		// case-test:
		byteCode.emit(short(byteCode.getOpIndex()), caseTestLoc);
		node->expr->visit(this);

		size_t i = 0;
		for (const auto& caseNode : node->cases)
		{
			for (const auto& caseExpr : caseNode.exprList)
			{
				if (caseExpr)
				{
					byteCode.emit(opcode::OP_COPY_LAST_OP);
					caseExpr->visit(this);
					byteCode.emit(opcode::OP_EQ);
					byteCode.emit(opcode::OP_SET_INDEX_TRUE);
				}
				else byteCode.emit(opcode::OP_SET_INDEX);

				byteCode.emitDynamicNumber(label_addr[caseStartOp[i++]]);
			}
		}

		setLocation(new_break_label, byteCode.getOpIndex());

		// Since we are consuming a copy for each case-test, we need to pop
		// the original value off the top of the stack.
		//if (node->expr->expressionType() == ExpressionType::EXPR_FUNCTION) // note: no idea why this was here
		byteCode.emit(opcode::OP_INDEX_DEC);
		leaveNamed(node);
	}

	// restore labels
	break_label = save_labels[0];
	continue_label = save_labels[1];
	success_label = save_labels[2];
	fail_label = save_labels[3];
}

// not implemented: should never occur
void GS2CompilerVisitor::Visit(StatementNode *node) { Visit((Node *)node); }
void GS2CompilerVisitor::Visit(ExpressionNode *node) { Visit((Node *)node); }
